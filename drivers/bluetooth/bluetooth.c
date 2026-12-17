#include <stdio.h>
#include <string.h>
#include "syscode.h"
#include "bluetooth.h"

void clean_invalidate_dcache(void);

#define REG(address) (*(volatile uint32_t *)(uintptr_t)(address))
#define CTRL(offset) REG(0x8b000000u + (offset))

static int power_up(void)
{
    // Stock Thumb routine 0x2f6b2, with a bounded power-state wait.
    CTRL(0x1068) = 1u << 26;
    CTRL(0x274) &= ~(1u << 25);
    CTRL(0x22c) &= ~(1u << 18);
    CTRL(0x22c) &= ~(1u << 16);
    uint32_t start = sys_timer_ms();
    while ((CTRL(0x278) >> 10) & 31)
        if (sys_timer_ms() - start >= 100)
            return 0;
    return 1;
}

void bt_test(const struct bt_packet *packet, char *status)
{
    uintptr_t sp;
    __asm__ volatile ("mov %0, sp" : "=r"(sp));
    if (sp < 0x143b0000 || sp >= 0x143c0000 ||
        packet->iram[0] != 0x47d8 || packet->iram[1] != 0x1000b109) {
        strcpy(status, "BT layout error");
        return;
    }
    printf("BT start SP=%x power=%x\n", (unsigned)sp, (unsigned)CTRL(0x278));
    fflush(stdout);
    if (!power_up()) {
        strcpy(status, "BT power timeout");
        return;
    }
    CTRL(0x10a8) = 1u << 29;
    CTRL(0x280) |= 0x8001c;
    void *iram = (void *)0x40002800;
    void *psram = (void *)BT_RAM_BASE;
    memset(iram, 0, 0x5800);
    memset(psram, 0, BT_RAM_SIZE);
    memcpy(iram, packet->iram, BT_IRAM_SIZE);
    memcpy(psram, packet->code, BT_CODE_SIZE);
    clean_invalidate_dcache();
    if (memcmp(iram, packet->iram, BT_IRAM_SIZE) ||
        memcmp(psram, packet->code, BT_CODE_SIZE)) {
        strcpy(status, "BT RAM error");
        return;
    }

    // Stock 0x37f10 maps PSRAM relative to the start of external RAM.
    CTRL(0x10a8) = 1u << 15;
    CTRL(0x2a0) = 1;
    CTRL(0x2a8) = BT_RAM_BASE - 0x14000000u;
    CTRL(0x2b0) = BT_RAM_SIZE;
    memcpy(psram, packet->config, BT_CONFIG_SIZE);
    clean_invalidate_dcache();
    volatile uint8_t *shared = (volatile uint8_t *)0x30100000;
    shared[0x320] = 0;
    for (unsigned i = 0; i < 8; i++)
        shared[0x322 + i] = 0;
    printf("BT mapped base=%x size=%x\n", (unsigned)CTRL(0x2a8), (unsigned)CTRL(0x2b0));
    fflush(stdout);

    CTRL(0x280) &= ~0x8001cu;
    CTRL(0x10a8) = 1;
    CTRL(0x1068) = 1u << 26;
    CTRL(0x2068) = 1u << 26;
    uint32_t start = sys_timer_ms();
    while (shared[0x320] != 1) {
        if (sys_timer_ms() - start >= 2000) {
            CTRL(0x1068) = 1u << 26;
            strcpy(status, "BT timeout");
            return;
        }
    }
    char version[9] = {0};
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t byte = shared[0x322 + i];
        if (!byte)
            break;
        version[i] = byte >= 32 && byte < 127 ? byte : '?';
    }
    shared[0x320] = 0;
    sprintf(status, "BT %s", version);
    printf("BT ready after %u ms\n", (unsigned)(sys_timer_ms() - start));
}
