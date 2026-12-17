/* PiOS block interface for the VITA IV. One cooperative caller at a time.
 * Never replay I/O after an error, especially after a partial CMD24. */
#include "sd_ro.h"

#if !PI_SD_WRITE_TRIAL || !PI_SD_READ_DMA
#error "The PiOS media interface requires single-sector SDMA reads and writes"
#endif

#define MEDIA_API __attribute__((noinline, used))
static unsigned sectors;
static uint8_t verification[512];

MEDIA_API int media_close(void)
{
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
                return sectors;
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
    if (!data || lba >= sectors)
        return SD_RO_RANGE;
    int result = sd_ro_read(0, lba, data);
    if (result)
        media_close();
    return result;
}

MEDIA_API int media_write(unsigned lba, const unsigned char *data)
{
    if (!data || lba >= sectors)
        return SD_RO_RANGE;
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
    if (result)
        media_close();
    return result;
}
