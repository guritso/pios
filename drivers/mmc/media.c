/* PiOS block interface for the VITA IV. One cooperative caller at a time.
 * Never replay I/O after an error, including partial multi-block writes. */
#include "sd_ro.h"

#if !PI_SD_WRITE_TRIAL || !PI_SD_READ_DMA
#error "The PiOS media interface requires SDMA reads and writes"
#endif

#define MEDIA_API __attribute__((noinline, used))
static unsigned sectors;
static uint8_t verification[512];

struct sd_latency sd_latency[2];
static unsigned started, blocks, writing;
static int pending, completion;
static int *ticket;

void media_track(int *status)
{
    *status=pending ? SD_RO_PENDING : completion;
    if (pending) ticket=status;
}

static unsigned clock_ms(void)
{
    return *(volatile uint32_t *)0x8100300cu;
}

static int complete(int rc)
{
    struct sd_latency *s=&sd_latency[writing];
    unsigned elapsed=clock_ms()-started;
    s->requests++;
    s->sectors+=blocks;
    s->batches+=blocks>1;
    s->total_ms+=elapsed;
    if (elapsed>s->max_ms) s->max_ms=elapsed;
    if (rc<0) {
        ++s->errors;
        sectors=0;
        sd_ro_close();
    }
    if (ticket) {
        *ticket=rc;
        ticket=0;
    }
    pending=0;
    return completion=rc;
}

int media_poll(void)
{
    if (!pending) return completion;
    int rc=sd_batch_poll();
    return rc==SD_RO_PENDING ? rc : complete(rc);
}

int media_wait(void)
{
    while (pending) media_poll();
    return completion;
}

int media_submit(unsigned lba,unsigned count,const uint8_t *src,uint8_t *dst)
{
    if (pending) return SD_RO_BUSY;
    if (lba>=sectors || count>sectors-lba || count<2 || count>SD_BATCH ||
        (!src)==(!dst)) return SD_RO_RANGE;
    started=clock_ms();
    blocks=count;
    writing=src!=0;
    int rc=sd_batch_start(lba,count,src,dst);
    if (rc!=SD_RO_PENDING) return complete(rc);
    pending=1;
    return rc;
}

MEDIA_API int media_close(void)
{
    media_wait();
    sectors = 0;
    return sd_ro_close();
}

/* The boot SDK's millisecond counter. Do not rely on it advancing if the
 * clock domain is down. sd_ro_init also bounds total elapsed time to 3 s. */
MEDIA_API unsigned media_open(void)
{
    const volatile uint32_t *timer = (const volatile uint32_t *)0x8100300cu;
    if (sectors)
        return sectors;
    for (unsigned steps = 0; steps < 3100; ++steps) {
        int result = sd_ro_init();
        if (result == SD_RO_OK) {
            sectors = sd_ro_sectors();
            if (sectors)
                { completion=0; return sectors; }
            break;
        }
        if (result != SD_RO_PENDING)
            break;
        uint32_t start = *timer;
        unsigned spins = 0;
        while (*timer == start && ++spins < 65536) {}
        if (spins == 65536)
            break;
    }
    media_close();
    return 0;
}

MEDIA_API int media_read(unsigned lba, unsigned char *data)
{
    if (!data || media_wait()<0 || lba >= sectors)
        return SD_RO_RANGE;
    started=clock_ms(); blocks=1; writing=0;
    int result = sd_ro_read(0, lba, data);
    return complete(result);
}

MEDIA_API int media_write(unsigned lba, const unsigned char *data)
{
    if (!data || media_wait()<0 || lba >= sectors)
        return SD_RO_RANGE;
    started=clock_ms(); blocks=1; writing=1;
    int result = sd_trial_write(0, lba, data);
    if (!result)
        result = sd_ro_read(0, lba, verification);
    if (!result) {
        for (unsigned i = 0; i < sizeof verification; ++i)
            if (verification[i] != data[i]) {
                result = SD_RO_IO;
                break;
            }
    }
    return complete(result);
}
