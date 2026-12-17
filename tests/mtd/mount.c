/* Read-only FatFs integration on the unmodified VITA NV map. */
#include "drivers/mtd/nv.h"
#include "ff.h"
#include "diskio.h"
#include <assert.h>
#include <stdio.h>

static unsigned capacity;

DSTATUS disk_initialize(BYTE dev)
{
    if (dev)
        return STA_NOINIT;
    capacity = nv_open();
    return capacity ? STA_PROTECT : STA_NOINIT;
}

DSTATUS disk_status(BYTE dev)
{
    return dev || !capacity ? STA_NOINIT : STA_PROTECT;
}

DRESULT disk_read(BYTE dev, BYTE *data, LBA_t sector, UINT count)
{
    if (dev || !count || sector >= capacity || count > capacity - sector)
        return RES_PARERR;
    while (count--) {
        if (nv_read(sector++, data))
            return RES_ERROR;
        data += 512;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE dev, const BYTE *data, LBA_t sector, UINT count)
{
    (void)dev; (void)data; (void)sector; (void)count;
    assert(0);
    return RES_WRPRT;
}

DRESULT disk_ioctl(BYTE dev, BYTE cmd, void *arg)
{
    (void)dev; (void)cmd; (void)arg;
    return RES_PARERR;
}

#if !FF_FS_NORTC
DWORD get_fattime(void) { return 0; }
#endif

int main(void)
{
    FATFS fs;
    DIR root;
    FILINFO info;
    assert(f_mount(&fs, "0:", 1) == FR_OK);
    assert(fs.fs_type == FS_FAT12 && fs.n_fatent == 122 && fs.database == 34);
    assert(f_opendir(&root, "0:/") == FR_OK);
    do {
        assert(f_readdir(&root, &info) == FR_OK);
    } while (info.fname[0]);
    assert(f_closedir(&root) == FR_OK);
    assert(f_mount(NULL, "0:", 0) == FR_OK);
    puts("FatFs: FAT12 mounted, root enumerated, no writes");
}
