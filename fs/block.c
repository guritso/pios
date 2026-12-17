#include <string.h>
#include <stdio.h>
#include "pios.h"
#ifdef __arm__
#include "drivers/mmc/sd_ro.h"
#endif
#include "pios/storage.h"
#include "vendor/fatfs/diskio.h"

enum { RAM_SECTORS = 256, NV_SECTORS = 154 };
static FATFS volumes[FF_VOLUMES];
static unsigned capacity[FF_VOLUMES];
static BYTE tmp[RAM_SECTORS][512], changes[NV_SECTORS][512], dirty[NV_SECTORS];
static int sd_failed, counted_sd;
static unsigned scan_entry, scan_free;
static BYTE scan_buf[512];

static void sd_error(const char *operation, unsigned lba)
{
    char detail[60];
    unsigned fault = 0;
#ifdef __arm__
    fault = sd_ro_fault(NULL);
#endif
    if (fault)
        sprintf(detail, "err=%u step=%u cmd=%u why=%u", fault & 15, (fault >> 4) & 31,
                (fault >> 9) & 63, (fault >> 15) & 15);
    else if (!strcmp(operation, "mount"))
        strcpy(detail, "ENODEV");
    else
        sprintf(detail, "EIO lba=%u", lba);
    klog("sd", operation, detail);
}

/* This BPB is exclusively for the volatile 128 KiB /tmp disk.
 * There is no formatter for a card or for the phone's flash. */
void fs_init(void)
{
    if (capacity[RAM])
        return;
    BYTE *b = tmp[0];
    memcpy(b,
           "\xeb\x3c\x90"
           "PiOS    ",
           11);
    b[12] = 2;
    b[13] = 1;
    b[14] = 1;
    b[16] = 1;
    b[17] = 128;
    b[20] = 1;
    b[21] = 0xf8;
    b[22] = 1;
    b[24] = 1;
    b[26] = 1;
    b[38] = 0x29;
    memcpy(b + 43, "NO NAME    FAT12   ", 19);
    b[510] = 0x55;
    b[511] = 0xaa;
    tmp[1][0] = 0xf8;
    tmp[1][1] = tmp[1][2] = 0xff;
    capacity[RAM] = RAM_SECTORS;
    for (unsigned i = 0; i < FF_VOLUMES; i++) {
        char id[] = "0:";
        id[0] += i;
        f_mount(&volumes[i], id, 0);
    }
}

DSTATUS disk_status(BYTE d)
{
    if (d >= FF_VOLUMES || !capacity[d] || (d == SD && sd_failed))
        return STA_NOINIT;
    return d == STOCK ? STA_PROTECT : 0;
}

DSTATUS disk_initialize(BYTE d)
{
    if (d == SD && !sd_failed && !capacity[d]) {
        capacity[d] = media_open();
        if (capacity[d])
            klog("sd", "open", "ready");
        else
            sd_error("mount", 0);
    }
    if ((d == INTERNAL || d == STOCK) && !capacity[d] && nv_open() == NV_SECTORS)
        capacity[INTERNAL] = capacity[STOCK] = NV_SECTORS;
    return disk_status(d);
}

static int valid(BYTE d, LBA_t sector, UINT count)
{
    return !(disk_status(d) & STA_NOINIT) && count && sector < capacity[d] &&
           count <= capacity[d] - sector;
}

DRESULT disk_read(BYTE d, BYTE *buf, LBA_t sector, UINT count)
{
    if (!valid(d, sector, count))
        return RES_PARERR;
    for (; count; count--, sector++, buf += 512) {
        if (d == RAM)
            memcpy(buf, tmp[sector], 512);
        else if (d == SD) {
            if (media_read(sector, buf)) {
                sd_error("read", sector);
                sd_failed = 1;
                return RES_ERROR;
            }
        } else if (d == INTERNAL && dirty[sector])
            memcpy(buf, changes[sector], 512);
        else if (nv_read(sector, buf)) {
            char detail[40];
            sprintf(detail, "missing/conflict lba=%u", (unsigned)sector);
            klog("nv", "read", detail);
            return RES_ERROR;
        }
    }
    return RES_OK;
}

DRESULT disk_write(BYTE d, const BYTE *buf, LBA_t sector, UINT count)
{
    if (d == STOCK)
        return RES_WRPRT;
    if (!valid(d, sector, count))
        return RES_PARERR;
    for (; count; count--, sector++, buf += 512) {
        if (d == RAM)
            memcpy(tmp[sector], buf, 512);
        else if (d == SD) {
            // A mutation during the initial count invalidates partial results.
            scan_entry = 0;
            if (media_write(sector, buf)) {
                sd_error("write", sector);
                sd_failed = 1;
                return RES_ERROR;
            }
        } else if (d == INTERNAL) {
            memcpy(changes[sector], buf, 512);
            dirty[sector] = 1;
        } else
            return RES_WRPRT;
    }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE d, BYTE cmd, void *arg)
{
    (void)arg;
    if (disk_status(d) & STA_NOINIT)
        return RES_NOTRDY;
    return cmd == CTRL_SYNC ? RES_OK : RES_PARERR;
}

int eject_sd(void)
{
    if (copy_busy())
        return -1;
    f_mount(NULL, "1:", 0);
    int rc = media_close();
    capacity[SD] = 0;
    counted_sd = scan_entry = 0;
    sd_failed = rc != 0;
    f_mount(&volumes[SD], "1:", 0);
    return rc;
}

void mount_status(char *out)
{
    static const char *const kinds[] = {"unmounted", "FAT12", "FAT16", "FAT32"};
    static const char *const paths[] = {"/tmp", "/sd", "/internal", "/stock"};
    const char *source[] = {"RAM", platform == VITA_BOARD ? "card" : "image", "RAM overlay",
                            platform == VITA_BOARD ? "NV ro" : "backup ro"};
    *out = 0;
    for (unsigned i = 0; i < FF_VOLUMES; i++) {
        unsigned type = volumes[i].fs_type;
        const char *state = i == SD && sd_failed ? "I/O fault"
                            : type < 4           ? kinds[type]
                                                 : "unsupported";
        sprintf(out + strlen(out), "%s%s %s (%s)", i ? "\n" : "", paths[i], state, source[i]);
    }
}

/* Count a FAT32 sector per scheduler round on hardware. Use a separate
 * buffer so lookups and the FAT window can run between reads. */
void disk_scan_tick(void)
{
    FATFS *fs = &volumes[SD];
    if (!scan_entry || copy_busy())
        return;
    unsigned budget = platform == VITA_BOARD ? 1 : 16;
    while (budget--) {
        if (sd_failed || fs->fs_type != FS_FAT32 ||
            disk_read(SD, scan_buf, fs->fatbase + scan_entry / 128, 1) != RES_OK) {
            scan_entry = 0;
            return;
        }
        do {
            BYTE *p = scan_buf + 4 * (scan_entry % 128);
            if (!(p[0] | p[1] | p[2] | (p[3] & 15)))
                ++scan_free;
            ++scan_entry;
        } while (scan_entry % 128 && scan_entry < fs->n_fatent);
        if (scan_entry == fs->n_fatent) {
            fs->free_clst = scan_free;
            counted_sd = 1;
            scan_entry = 0;
            klog("sd","scan","ready");
            return;
        }
    }
}

/* Count 512-byte sectors, never multiply a card's capacity by 512 in 32 bits. */
static void size_text(char *out, unsigned sectors)
{
    if (sectors < 2) {
        sprintf(out, "%uB", sectors * 512);
        return;
    }
    unsigned shift = 1;
    const char *unit = "KMGT";
    while ((sectors >> shift) >= 1024 && shift < 31) {
        shift += 10;
        ++unit;
    }
    unsigned whole = sectors >> shift;
    unsigned rest = sectors - (whole << shift);
    unsigned tenth = shift == 1 ? rest * 5 : ((rest >> (shift - 10)) * 10 + 512) >> 10;
    if (tenth == 10) {
        ++whole;
        tenth = 0;
    }
    if (tenth)
        sprintf(out, "%u.%u%c", whole, tenth, *unit);
    else
        sprintf(out, "%u%c", whole, *unit);
}

void disk_report(char *out, unsigned mode)
{
    static const char *const paths[] = {"/tmp", "/sd", "/internal", "/stock"};
    static const char *const names[] = {"ram0", "mmcblk0", "nv-cow", "nv-ro"};
    fs_init();
    strcpy(out, mode == 2 ? "NAME SIZE MOUNT" :
                mode == 1 ? "FS Size Used Free" : "FS Total Used Free (512B)");
    for (unsigned d = 0; d < FF_VOLUMES; ++d) {
        char id[] = "0:";
        id[0] += d;
        char *row = out + strlen(out);
        char size[16], used[16], free_space[16];
        if (mode == 2) {
            if (!capacity[d] && !(d == SD && sd_failed))
                disk_initialize(d);
            if (capacity[d])
                size_text(size, capacity[d]);
            else
                strcpy(size, "-");
            const char *state = d == SD && sd_failed ? "EIO" :
                !capacity[d] ? "ENODEV" : volumes[d].fs_type ? paths[d] : "-";
            sprintf(row, "\n%s %s %s", names[d], size, state);
            continue;
        }
        FATFS *fs;
        DWORD available;
        // Recount once on the first df after mount, even with stale FAT32
        // FSInfo. Normal writes can still maintain the on-disk summary.
        FRESULT rc = FR_OK;
        if (d == SD && !counted_sd) {
            DIR root;
            rc = f_opendir(&root, id);
            if (!rc) {
                f_closedir(&root);
                FATFS *card = &volumes[d];
                if (card->fs_type == FS_FAT32 && platform != NATIVE_SIM) {
                    if (!scan_entry) {
                        scan_entry = 2;
                        scan_free = 0;
                        klog("sd","scan","start");
                    }
                    sprintf(out, "SD scan %u/%u", scan_entry-2, (unsigned)card->n_fatent-2);
                    return;
                }
                card->free_clst = 0xffffffffu;
            }
        }
        if (!rc)
            rc = f_getfree(id, &available, &fs);
        if (!rc && d == SD)
            counted_sd = 1;
        if (rc || available > fs->n_fatent - 2 ||
            fs->n_fatent - 2 > capacity[d] / fs->csize) {
            sprintf(row, "\n%s %s", paths[d], rc && !(d == SD && sd_failed) ? fs_error(rc) : "EIO");
            continue;
        }
        unsigned total = (fs->n_fatent - 2) * fs->csize;
        unsigned spare = available * fs->csize;
        if (mode == 1) {
            size_text(size, total);
            size_text(used, total - spare);
            size_text(free_space, spare);
            sprintf(row, "\n%s %s %s %s", paths[d], size, used, free_space);
        } else
            sprintf(row, "\n%s %u %u %u", paths[d], total, total - spare, spare);
    }
}
