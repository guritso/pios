#include "drivers/mmc/sd_ro.c"
#include "drivers/mmc/media.c"

struct sys_data sys_data = {.chip_id = 0x65620001u};

void clean_invalidate_dcache_range(void *first, void *last)
{
    /* The emulator has no hardware cache. */
    __asm__ volatile ("" : : "r"(first), "r"(last) : "memory");
}

__attribute__((section(".entry")))
int step(unsigned op, uint32_t lba, uint8_t *dst)
{
    switch (op) {
    case 0: return media_open();
    case 1: return media_read(lba, dst);
    case 2: return media_close();
    case 3: return sd_ro_sectors();
    case 8: return media_write(lba, dst);
    default: return -99;
    }
}
