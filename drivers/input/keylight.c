/* Vita IV keypad light: SC6531E specification sections 12.6 and 13.1.1.81.
 * Sole writer in PiOS, called from SVC or the cooperative keypad poll,
 * never from an IRQ. The LCD and charger are separate. */
#include <stdint.h>
#include "pios.h"
#include "pios/proc.h"
#include "pios/light.h"
#include "keylight.h"

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
enum {
    ADI_STATUS = 0x82000004u, ADI_REQUEST = 0x82000008u, ADI_REPLY = 0x8200000cu,
    FIFO_EMPTY = 1u << 21, FIFO_FULL = 1u << 22,
    KPLED_REG = 0x540, KPLED_ADDR = 0x82001000u + KPLED_REG,
    POWER_DOWN = 1u << 11, CURRENT = 0xf000u, FIELDS = CURRENT | POWER_DOWN
};

static int fifo_is(unsigned mask, unsigned value)
{
    for (unsigned i = 0; i < 256; ++i)
        if ((REG32(ADI_STATUS) & mask) == value) return 1;
    return 0;
}

static int read_kpled(unsigned *value)
{
    if (!fifo_is(FIFO_EMPTY, FIFO_EMPTY)) return -ETIMEDOUT_;
    REG32(ADI_REQUEST) = KPLED_REG;
    int error = -ETIMEDOUT_;
    for (unsigned i = 0; i < 256; ++i) {
        unsigned reply = REG32(ADI_REPLY);
        if (reply >> 31) continue;
        if ((reply >> 16) != KPLED_REG) {
            /* A posted request can leave the previous register in the latch. */
            error = -EIO_;
            continue;
        }
        *value = reply & 0xffffu;
        return 0;
    }
    return error;
}

/* Keep this write target fixed. Verify the hardware fields rather than cache
 * the requested state. On an uncertain write, return an error; do not issue
 * a corrective write that could undo a change on the other bus master. */
static int write_checked(unsigned *previous, unsigned next)
{
    unsigned value;
    if (!((*previous ^ next) & FIELDS)) return 0;
    if (!fifo_is(FIFO_FULL, 0)) return -ETIMEDOUT_;
    REG32(KPLED_ADDR) = next;
    int rc = read_kpled(&value); /* waits for write FIFO to drain */
    if (rc < 0) return rc;
    if ((next ^ value) & FIELDS) return -EIO_;
    *previous = value;
    return 0;
}

/* Only a light enabled by the input policy is owned by its timeout.
 * Explicit commands and notification writers take ownership on success;
 * an already-lit inherited or manually controlled sink is left alone. */
enum { KEYLIGHT_TIMEOUT_MS = 5000, KEYLIGHT_RETRY_MS = 1000 };
static unsigned last_active, off_delay;
static int automatic, held;

static int set_level(unsigned v, unsigned level)
{
    if (!level) return write_checked(&v, v | POWER_DOWN);
    unsigned code = (level - 1) << 12;
    if (v & POWER_DOWN) {
        /* Program the safe current before enabling an inherited disabled
         * sink; never briefly enable its possibly much higher old setting. */
        int rc = write_checked(&v, (v & ~CURRENT) | code);
        if (rc < 0) return rc;
    }
    return write_checked(&v, (v & ~FIELDS) | code);
}

int keylight_control(unsigned op, unsigned level)
{
    if (op != LIGHT_KEYPAD_READ && op != LIGHT_KEYPAD_WRITE) return -EINVAL_;
    if (op == LIGHT_KEYPAD_WRITE && level > KEYLIGHT_STOCK_LEVEL) return -EINVAL_;
    if (platform != VITA_BOARD) return -ENODEV_;
    unsigned v;
    int rc = read_kpled(&v);
    if (rc < 0) return rc;
    if (op == LIGHT_KEYPAD_READ) return (v & POWER_DOWN) ? 0 : (int)(1 + (v >> 12));
    rc = set_level(v, level);
    if (!rc) automatic = 0;
    return rc;
}

void keylight_activity(int active)
{
    if (platform != VITA_BOARD) return;
    if (active) {
        if (!held && !automatic) {
            unsigned v;
            if (!read_kpled(&v) && (v & POWER_DOWN) &&
                !set_level(v, KEYLIGHT_STOCK_LEVEL))
                automatic = 1;
        }
        held = 1;
        if (automatic) {
            last_active = uptime_ms;
            off_delay = KEYLIGHT_TIMEOUT_MS;
        }
        return;
    }
    if (held && automatic) last_active = uptime_ms;
    held = 0;
    if (!automatic || uptime_ms - last_active < off_delay) return;
    unsigned v;
    if (!read_kpled(&v)) {
        /* Do not undo a change by another hardware owner. */
        if ((v & POWER_DOWN) || (v & CURRENT) != (KEYLIGHT_STOCK_LEVEL - 1u) << 12 ||
            !set_level(v, 0)) {
            automatic = 0;
            return;
        }
    }
    /* A busy/failed ADI transaction must not cause a tight retry loop. */
    last_active = uptime_ms;
    off_delay = KEYLIGHT_RETRY_MS;
}
