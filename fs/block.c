#include "pios/memory.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "pios.h"
#include "pios/crash.h"
#if defined(__arm__) || defined(PIOS_TEST_DMA)
#include "drivers/mmc/sd_ro.h"
#endif
#include "pios/storage.h"
#include "pios/bin.h"
#include "pios/pkg.h"
#include "pios/fd.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "pios/swap.h"
#include "vendor/fatfs/diskio.h"

enum {
    RAM_SECTORS = 256, RUN_SECTORS = 128, NV_SECTORS = 154, SECT_BYTES = 512,
    RAM_FAT = 1, RAM_ROOT = 2, RAM_ROOT_SECTORS = 8,
    RAM_DATA = RAM_ROOT + RAM_ROOT_SECTORS, PAGE_SECTORS = PAGE_SIZE / SECT_BYTES,
    RAM_BLOCKS = RAM_SECTORS / PAGE_SECTORS
};
static FATFS volumes[FF_VOLUMES];
static unsigned capacity[FF_VOLUMES];
static BYTE *ram_blocks[RAM_BLOCKS], *run_blocks[RUN_SECTORS/PAGE_SECTORS];
static BYTE **sparse_pages(unsigned drive) { return drive == RUN ? run_blocks : ram_blocks; }
static unsigned sparse_count(unsigned drive)
{ return drive == RUN ? RUN_SECTORS/PAGE_SECTORS : RAM_BLOCKS; }
/* /internal is a volatile, sparse COW view of the read-only stock NV.
 * Do not reserve a second copy of that volume before any writes. */
static BYTE *nv_overlay[(NV_SECTORS+PAGE_SECTORS-1)/PAGE_SECTORS];
static BYTE nv_dirty[(NV_SECTORS+7)/8];
static int sd_failed;
static unsigned sd_write_serial; /* metadata proof is invalidated by SD mutations */
static int tmp_sd_guard;
static const char *policy_guard;
static DIR tmp_container, tmp_session;
static unsigned tmp_next;
static int tmp_scanning;
static int gc_running(void);
#ifdef __arm__
static int boot_sd_state, boot_tmp_pending;
#endif
static char tmp_native[24];
static BYTE scan_buf[512];
static BYTE swap_fat[2][512];

static LBA_t verified_fat[2];

enum { FAT_MATCH, FAT_MISMATCH, FAT_READ_ERROR };

static int sd_volume_busy(unsigned drive);
static int guards_sd(void) { return tmp_sd_guard || policy_guard || swap_sd_pinned(); }
static const char *guard_owner(void) { return policy_guard ? policy_guard : tmp_sd_guard ? "/tmp" : "swap"; }

static void sd_error(const char *operation, unsigned lba);

static DRESULT read_sd_raw(LBA_t sector, BYTE *out)
{
    if (sd_failed || sector >= capacity[SD])
        return RES_NOTRDY;
    if (media_read(sector,out)) {
        sd_error("read",sector);
        sd_failed=1;
        return RES_ERROR;
    }
    return RES_OK;
}

/* Verify metadata through the driver, not disk_read (which calls us).
 * A mismatched FAT sector cannot guide allocation or permit data writes.
 * This is an on-access guard, not a scan or repair of the whole card. */
static int compare_fat_sector(const FATFS *fs, LBA_t sector, BYTE *primary)
{
    if (read_sd_raw(sector,primary) != RES_OK)
        return FAT_READ_ERROR;
    if (fs->n_fats == 1)
        return FAT_MATCH;
    if (read_sd_raw(sector+fs->fsize,swap_fat[1]) != RES_OK)
        return FAT_READ_ERROR;
    return memcmp(primary,swap_fat[1],512) ? FAT_MISMATCH : FAT_MATCH;
}

static int primary_fat(const FATFS *fs, LBA_t sector)
{
    return fs->n_fats == 2 && sector >= fs->fatbase && sector-fs->fatbase < fs->fsize;
}

static DRESULT read_fat_checked(const FATFS *fs, LBA_t sector, BYTE *primary)
{
    int result=compare_fat_sector(fs,sector,primary);
    if (result == FAT_MATCH) {
        if (verified_fat[0] != sector) {
            verified_fat[1]=verified_fat[0];
            verified_fat[0]=sector;
        }
        return RES_OK;
    }
    klog(guard_owner(),"SD guard",
         result == FAT_MISMATCH ? "FAT copies differ; I/O blocked" : "FAT read failed; I/O blocked");
    sd_failed=1;
    return RES_ERROR;
}

/* Card I/O is exclusive to PiOS. Reuse the last verified sectors for
 * consecutive data writes; explicitly forget their identity when FatFs
 * updates either copy. No check runs for ordinary I/O with SD swap off. */
static DRESULT check_data_fat(const FATFS *fs, LBA_t sector)
{
    if (fs->n_fats != 2 || sector < fs->database || !fs->csize)
        return RES_OK;
    DWORD cluster=(sector-fs->database)/fs->csize+2;
    if (cluster >= fs->n_fatent)
        return RES_PARERR;
    DWORD off=fs->fs_type == FS_FAT32 ? cluster*4
              : fs->fs_type == FS_FAT16 ? cluster*2 : cluster+cluster/2;
    LBA_t first=off/512;
    LBA_t last=first+(fs->fs_type == FS_FAT12 && off%512 == 511);
    if (last >= fs->fsize) return RES_PARERR;
    for (LBA_t i=first; i<=last; ++i) {
        LBA_t fat=fs->fatbase+i;
        if (fat != verified_fat[0] && fat != verified_fat[1] &&
            read_fat_checked(fs,fat,swap_fat[0]) != RES_OK)
            return RES_ERROR;
    }
    return RES_OK;
}

int sd_health(const char *origin)
{
    static DIR root;
    fs_init();
    FATFS *fs=&volumes[SD];
    if (fs->wflag) {
        klog(origin,"SD guard","pending FAT changes; close open files");
        return -EBUSY_;
    }
    FRESULT rc = f_opendir(&root, "1:/");
    if (rc) {
        klog(origin, "SD mount", fs_error(rc));
        return fs_errno(rc);
    }
    rc = f_closedir(&root);
    if (rc) {
        klog(origin, "SD mount", fs_error(rc));
        return fs_errno(rc);
    }
    if (fs->pdrv != SD || fs->fs_type < FS_FAT12 || fs->fs_type > FS_FAT32 ||
        (fs->n_fats != 1 && fs->n_fats != 2) || !fs->fsize ||
        fs->fatbase >= capacity[SD] || fs->fsize > (capacity[SD]-fs->fatbase)/fs->n_fats ||
        fs->database < fs->fatbase+fs->fsize*fs->n_fats || fs->database >= capacity[SD] ||
        !fs->csize || fs->n_fatent < 3 ||
        fs->n_fatent-2 > (capacity[SD]-fs->database)/fs->csize) {
        klog(origin, "SD guard", "invalid FAT geometry");
        return -EIO_;
    }
    int compare = compare_fat_sector(fs,fs->fatbase,swap_fat[0]);
    if (compare != FAT_MATCH) {
        klog(origin, "SD guard",
             compare == FAT_MISMATCH ? "FAT copies differ at first sector" : "FAT read failed");
        return -EIO_;
    }
    unsigned flags = fs->fs_type == FS_FAT16 ? swap_fat[0][3] >> 6
                     : fs->fs_type == FS_FAT32 ? (swap_fat[0][7] >> 2) & 3 : 3;
    if (flags != 3) {
        klog(origin, "SD guard",
             !(flags & 2) ? "FAT dirty; check card offline" : "FAT I/O flag; check card offline");
        return -EIO_;
    }
    /* Do not let FatFs reuse an unchecked FAT window left by ordinary I/O. */
    fs->winsect=(LBA_t)-1;
    verified_fat[0]=fs->fatbase;
    verified_fat[1]=(LBA_t)-1;
    return 0;
}

int sd_swap_health(void) { return sd_health("swap"); }

int sd_create_root_home(void)
{
    if (copy_busy()) return -EBUSY_;
    int err = sd_health("login");
    if (err) return err;
    policy_guard = "login";
    FRESULT fr = f_mkdir("1:/root");
    policy_guard = NULL;
    return fs_errno(fr);
}

/* Read the boot policy under the same mirror checks as /tmp and swap.
 * The caller reserves one extra byte for the terminating NUL. */
int sd_read_fstab(char *buf, unsigned capacity)
{
    int err = sd_health("fstab");
    if (err) return err;
    policy_guard = "fstab";
    FIL file;
    FRESULT fr = f_open(&file, "1:/etc/fstab", FA_READ);
    if (!fr) {
        UINT count = 0;
        if (f_size(&file) > capacity)
            err = -E2BIG_;
        else {
            fr = f_read(&file, buf, f_size(&file), &count);
            if (fr || count != f_size(&file)) err = -EIO_;
            buf[count] = 0;
            if (strlen(buf) != count) err = -EINVAL_;
        }
        fr = f_close(&file);
    }
    policy_guard = NULL;
    return err ? err : fs_errno(fr);
}

/* A device-wide idle policy is stored separately from application settings.
 * Use the guarded FAT path, stage+read back the replacement before renaming,
 * and retain the prior file until the new one has become the active policy. */
static const char display_policy_path[] = "1:/etc/pios/display.conf";
static const char display_policy_new[] = "1:/etc/pios/display.new";
static const char display_policy_bak[] = "1:/etc/pios/display.bak";

static int display_policy_read_file(const char *path, char *buf, unsigned cap)
{
    FIL file;
    FRESULT fr = f_open(&file, path, FA_READ);
    if (fr) return fs_errno(fr);
    unsigned len = f_size(&file);
    UINT count = 0;
    int rc = !len || len > cap ? -EINVAL_ : 0;
    if (!rc && ((fr = f_read(&file, buf, len, &count)) || count != len))
        rc = fr ? fs_errno(fr) : -EIO_;
    if (!rc && memchr(buf, 0, count)) rc = -EINVAL_;
    fr = f_close(&file);
    if (!rc && fr) rc = fs_errno(fr);
    return rc ? rc : (int)count;
}

static int policy_read(const char *owner,const char *path,const char *bak,char *buf,unsigned capacity)
{
    int rc = sd_health(owner);
    if (rc) return rc;
    policy_guard = owner;
    rc = display_policy_read_file(path, buf, capacity);
    if (rc == -ENOENT_)
        rc = display_policy_read_file(bak, buf, capacity);
    policy_guard = NULL;
    return rc;
}

static int display_policy_dir(const char *path)
{
    FILINFO info;
    FRESULT fr = f_stat(path, &info);
    if (!fr) return info.fattrib & AM_DIR ? 0 : -ENOTDIR_;
    if (fr != FR_NO_FILE && fr != FR_NO_PATH) return fs_errno(fr);
    return fs_errno(f_mkdir(path));
}

/* Volatile locks live on a different sparse volume from /tmp. Even an SD
 * mount/unmount cannot change their lifetime. No pages until first use. */
int run_prepare_user(unsigned uid)
{
    static int boot_user_ready;
    if (uid > INT32_MAX) return -EINVAL_;
    if (!boot_user_ready && uid) {
        int rc=run_prepare_user(0);
        if (rc) return rc;
    }
    if (!uid && boot_user_ready) return 0;
    fs_init();
    int rc = display_policy_dir("4:/user");
    if (!rc) {
        char path[24];
        snprintf(path,sizeof path,"4:/user/%u",uid);
        rc=display_policy_dir(path);
    }
    if (!rc && !uid) boot_user_ready=1;
    return rc;
}

/* Only a validated numeric UID can reach this helper. Never create a
 * home on an unverified filesystem or replace an unrelated file. */
int sd_prepare_home(unsigned uid)
{
    if (copy_busy()) return -EBUSY_;
    int rc=sd_health("home");
    if (rc) return rc;
    policy_guard="home";
    rc=display_policy_dir("1:/home");
    if (!rc) {
        char path[24];
        snprintf(path,sizeof path,"1:/home/%u",uid);
        rc=fs_errno(f_mkdir(path));
    }
    policy_guard=NULL;
    return rc;
}

int sd_prepare_var_tmp(void)
{
    FILINFO info;
    fs_init();
    FRESULT fr=f_stat("1:/var/tmp",&info);
    if (!fr) return (info.fattrib&AM_DIR) ? 0 : -ENOTDIR_;
    if (fr!=FR_NO_FILE && fr!=FR_NO_PATH) return fs_errno(fr);
    if (copy_busy()) return -EBUSY_;
    int rc=sd_health("/var/tmp");
    if (rc) return rc;
    policy_guard="/var/tmp";
    rc=display_policy_dir("1:/var");
    if (!rc) rc=display_policy_dir("1:/var/tmp");
    policy_guard=NULL;
    return rc;
}

static int display_policy_remove(const char *path)
{
    FRESULT fr = f_unlink(path);
    return fr == FR_NO_FILE || fr == FR_NO_PATH ? 0 : fs_errno(fr);
}

static int policy_write(const char *owner,const char *path,const char *new_path,const char *bak,const char *buf,unsigned count)
{
    static FIL file;
    static FILINFO info;
    char check[64];
    int moved_old = 0;
    if (!count || count > sizeof check) return -EINVAL_;
    if (copy_busy()) return -EBUSY_;
    int rc = sd_health(owner);
    if (rc) return rc;
    policy_guard = owner;
    rc = display_policy_dir("1:/etc");
    if (!rc) rc = display_policy_dir("1:/etc/pios");
    if (rc) goto done;
    FRESULT fr = f_stat(path, &info);
    int had_old = fr == FR_OK;
    if (had_old && (info.fattrib & AM_DIR)) { rc = -EISDIR_; goto done; }
    if (!had_old && fr != FR_NO_FILE && fr != FR_NO_PATH) { rc = fs_errno(fr); goto done; }
    fr = f_open(&file, new_path, FA_CREATE_ALWAYS | FA_WRITE);
    if (fr) { rc = fs_errno(fr); goto done; }
    UINT written = 0;
    fr = f_write(&file, buf, count, &written);
    rc = fr ? fs_errno(fr) : written == count ? 0 : -ENOSPC_;
    fr = f_close(&file);
    if (!rc && fr) rc = fs_errno(fr);
    if (rc) goto done;
    rc = display_policy_read_file(new_path, check, sizeof check);
    if (rc != (int)count || memcmp(check, buf, count)) { rc = rc < 0 ? rc : -EIO_; goto done; }
    if (had_old) {
        rc = display_policy_remove(bak);
        if (rc) goto done;
        fr = f_rename(path, bak);
        if (fr) { rc = fs_errno(fr); goto done; }
        moved_old = 1;
    }
    fr = f_rename(new_path, path);
    if (fr) {
        rc = fs_errno(fr);
        if (moved_old) (void)f_rename(bak, path);
        goto done;
    }
    rc = 0;
    if (display_policy_remove(bak))
        klog(owner, "policy", "backup cleanup failed");
done:
    policy_guard = NULL;
    return rc;
}


int sd_read_display_policy(char *buf,unsigned capacity)
{ return policy_read("display", display_policy_path,display_policy_bak,buf,capacity); }
int sd_write_display_policy(const char *buf,unsigned count)
{ return policy_write("display",display_policy_path,display_policy_new,display_policy_bak,buf,count); }
int sd_read_keylight_policy(char *buf,unsigned cap)
{ return policy_read("keylight","1:/etc/pios/keylight.conf","1:/etc/pios/keylight.bak",buf,cap); }
int sd_write_keylight_policy(const char *buf,unsigned count)
{ return policy_write("keylight","1:/etc/pios/keylight.conf","1:/etc/pios/keylight.new","1:/etc/pios/keylight.bak",buf,count); }
int sd_read_audio_policy(char *buf,unsigned cap)
{ return policy_read("audio","1:/etc/pios/audio.conf","1:/etc/pios/audio.bak",buf,cap); }
int sd_write_audio_policy(const char *buf,unsigned count)
{ return policy_write("audio","1:/etc/pios/audio.conf","1:/etc/pios/audio.new","1:/etc/pios/audio.bak",buf,count); }
__attribute__((noinline)) int sd_read_battery_policy(char *buf,unsigned cap)
{ return policy_read("battery","1:/etc/pios/battery.conf","1:/etc/pios/battery.bak",buf,cap); }
__attribute__((noinline)) int sd_write_battery_policy(const char *buf,unsigned count)
{ return policy_write("battery","1:/etc/pios/battery.conf","1:/etc/pios/battery.new","1:/etc/pios/battery.bak",buf,count); }
int sd_read_vibrator_policy(char *buf,unsigned capacity)
{ return policy_read("vibrator","1:/etc/pios/vibrate.conf","1:/etc/pios/vibrate.bak",buf,capacity); }
int sd_write_vibrator_policy(const char *buf,unsigned count)
{ return policy_write("vibrator","1:/etc/pios/vibrate.conf","1:/etc/pios/vibrate.new","1:/etc/pios/vibrate.bak",buf,count); }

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

/* Only the virtual RAM drive uses this BPB. Unwritten RAM sectors do not
 * take up pages. Never format the physical card or NOR. */
static void ram_default(unsigned drive, BYTE *b, LBA_t sector)
{
    memset(b,0,SECT_BYTES);
    if (sector == RAM_FAT) {
        b[0]=0xf8; b[1]=b[2]=0xff;
        return;
    }
    if (sector != 0) return;
    memcpy(b,
           "\xeb\x3c\x90"
           "PiOS    ",
           11);
    b[12] = 2;
    b[13] = 1;
    b[14] = 1;
    b[16] = 1;
    b[17] = 128;
    b[19] = drive == RUN ? RUN_SECTORS : 0;
    b[20] = drive == RUN ? 0 : 1;
    b[21] = 0xf8;
    b[22] = 1;
    b[24] = 1;
    b[26] = 1;
    b[38] = 0x29;
    memcpy(b + 43, "NO NAME    FAT12   ", 19);
    b[510] = 0x55;
    b[511] = 0xaa;
}

static void ram_release(unsigned drive, unsigned index)
{
    BYTE **pages=sparse_pages(drive);
    BYTE *block=pages[index];
    if (!block) return;
#ifdef __arm__
    page_free((uintptr_t)block);
#else
    free(block);
#endif
    pages[index]=NULL;
}

__attribute__((noinline,used)) unsigned ramdisk_bytes(void)
{
    unsigned bytes=0;
    for (unsigned i=0;i<RAM_BLOCKS;++i)
        if (ram_blocks[i]) bytes+=PAGE_SIZE;
    return bytes;
}

static void ram_read(unsigned drive, LBA_t sector, BYTE *out)
{
    const BYTE *block=sparse_pages(drive)[sector/PAGE_SECTORS];
    if (block) memcpy(out,block+(sector%PAGE_SECTORS)*SECT_BYTES,SECT_BYTES);
    else ram_default(drive,out,sector);
}

static void ram_release_free_data(unsigned drive,const BYTE *fat)
{
    /* Keep the two blocks containing root/volume metadata. For blocks
     * wholly in the data area, a FAT12 update makes all-zero entries free. */
    for (unsigned i=(RAM_DATA+PAGE_SECTORS-1)/PAGE_SECTORS;i<sparse_count(drive);++i) {
        if (!sparse_pages(drive)[i]) continue;
        unsigned j;
        for (j=0;j<PAGE_SECTORS;++j) {
            unsigned cluster=i*PAGE_SECTORS+j-RAM_DATA+2;
            unsigned off=cluster+cluster/2;
            unsigned entry=fat[off]|((unsigned)fat[off+1]<<8);
            if (cluster&1 ? entry>>4 : entry&0xfffu) break;
        }
        if (j == PAGE_SECTORS) ram_release(drive,i);
    }
}

static DRESULT ram_write(unsigned drive,LBA_t sector, const BYTE *in)
{
    unsigned i=sector/PAGE_SECTORS;
    BYTE **pages=sparse_pages(drive);
    BYTE *block=pages[i];
    if (!block) {
#ifdef __arm__
        block=(BYTE *)page_alloc_for(MEM_FS);
#else
        block=kcalloc(MEM_FS, 1,PAGE_SIZE);
#endif
        if (!block) return RES_ERROR;
        if (!i) {
            ram_default(drive,block,0);
            ram_default(drive,block+SECT_BYTES,RAM_FAT);
        }
        pages[i]=block;
    }
    BYTE *dst=block+(sector%PAGE_SECTORS)*SECT_BYTES;
    memcpy(dst,in,SECT_BYTES);
    if (sector == RAM_FAT) ram_release_free_data(drive,dst);
    return RES_OK;
}

void fs_init(void)
{
    if (capacity[RAM])
        return;
    capacity[RAM] = RAM_SECTORS;
    capacity[RUN] = RUN_SECTORS;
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
#ifdef __arm__
        if (console_boot_initializing()) {
            int state = capacity[SD] ? 1 : -1;
            if (state != boot_sd_state) {
                boot_sd_state = state;
                console_boot_status(state > 0 ? 0 : -1,
                                    state > 0 ? "Opened" : "Open", "SD card");
            }
        }
#endif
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

static int nv_is_dirty(unsigned sector)
{
    return (nv_dirty[sector/8] >> (sector%8)) & 1u;
}

static BYTE *nv_overlay_sector(unsigned sector)
{
    return nv_overlay[sector/PAGE_SECTORS] + (sector%PAGE_SECTORS)*SECT_BYTES;
}

static DRESULT nv_overlay_write(unsigned sector, const BYTE *buf)
{
    unsigned index=sector/PAGE_SECTORS;
    if (!nv_overlay[index]) {
#ifdef __arm__
        nv_overlay[index]=(BYTE *)page_alloc_for(MEM_FS);
#else
        nv_overlay[index]=kcalloc(MEM_FS, 1,PAGE_SIZE);
#endif
        if (!nv_overlay[index]) return RES_ERROR;
    }
    memcpy(nv_overlay_sector(sector),buf,SECT_BYTES);
    nv_dirty[sector/8] |= (BYTE)(1u << (sector%8));
    return RES_OK;
}

#if defined(__arm__) || defined(PIOS_TEST_DMA)
/* Restrict batching to the cluster data area. FAT mirrors, reserved
 * sectors and the fixed FAT12/16 root retain single-sector semantics. */
static int sd_data_range(LBA_t sector,unsigned count)
{
    FATFS *fs=&volumes[SD];
    if (platform!=VITA_BOARD || !fs->fs_type || !fs->csize ||
        sector<fs->database || !valid(SD,sector,count)) return 0;
    return (sector+count-1-fs->database)/fs->csize+2 < fs->n_fatent;
}

static int submit_data(LBA_t sector,unsigned count,const BYTE *src,BYTE *dst)
{
    if (media_wait()<0) return SD_RO_IO;
    if (src && guards_sd()) {
        for (unsigned i=0;i<count;++i)
            if (check_data_fat(&volumes[SD],sector+i)!=RES_OK) return SD_RO_IO;
    }
    return media_submit(sector,count,src,dst);
}

/* No concurrent allocation is permitted on this open swap file. The
 * same mirror checks and media failure latch protect both access paths. */
int sd_swap_submit(FIL *file, FSIZE_t at, const BYTE *src, BYTE *dst, int *status)
{
    LBA_t sector;
    if (platform!=VITA_BOARD || !swap_sd_pinned()) return 0;
    if (file->obj.fs!=&volumes[SD] || sd_failed) return -1;
    if (f_swap_extent(file,at,PAGE_SECTORS,&sector)!=FR_OK) return -1;
    if (!sector) return 0;
    if (!sd_data_range(sector,PAGE_SECTORS)) return -1;
    if (submit_data(sector,PAGE_SECTORS,src,dst)!=SD_RO_PENDING) {
        sd_failed=1;
        return -1;
    }
    media_track(status);
    return 1;
}

int sd_swap_poll(int *status, int wait)
{
    if (*status==SD_RO_PENDING) {
        if (wait) media_wait();
        else media_poll();
    }
    if (*status<0) sd_failed=1;
    return *status;
}
#endif

#ifdef __arm__
static DRESULT data_io(LBA_t sector,unsigned count,const BYTE *src,BYTE *dst)
{
    int result=submit_data(sector,count,src,dst);
    if (result==SD_RO_PENDING) result=media_wait();
    if (result) {
        sd_error(src ? "write" : "read",sector);
        sd_failed=1;
        return RES_ERROR;
    }
    return RES_OK;
}
#endif

DRESULT disk_read(BYTE d, BYTE *buf, LBA_t sector, UINT count)
{
    if (!valid(d, sector, count))
        return RES_PARERR;
#ifdef __arm__
    if (d==SD && count>1 && sd_data_range(sector,count)) {
        while (count>1) {
            unsigned n=count>SD_BATCH ? SD_BATCH : count;
            if (data_io(sector,n,NULL,buf)!=RES_OK) return RES_ERROR;
            count-=n; sector+=n; buf+=n*SECT_BYTES;
        }
    }
#endif
    for (; count; count--, sector++, buf += 512) {
        if (d == RAM || d == RUN)
            ram_read(d,sector,buf);
        else if (d == SD) {
            FATFS *fs=&volumes[SD];
            DRESULT rc=guards_sd() && primary_fat(fs,sector)
                        ? read_fat_checked(fs,sector,buf) : read_sd_raw(sector,buf);
            if (rc != RES_OK) return rc;
        } else if (d == INTERNAL && nv_is_dirty(sector))
            memcpy(buf, nv_overlay_sector(sector), SECT_BYTES);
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
    if (d==SD) ++sd_write_serial;
    if (d == STOCK)
        return RES_WRPRT;
    if (!valid(d, sector, count))
        return RES_PARERR;
#ifdef __arm__
    if (d==SD && count>1 && sd_data_range(sector,count)) {
        while (count>1) {
            unsigned n=count>SD_BATCH ? SD_BATCH : count;
            if (data_io(sector,n,buf,NULL)!=RES_OK) return RES_ERROR;
            count-=n; sector+=n; buf+=n*SECT_BYTES;
        }
    }
#endif
    for (; count; count--, sector++, buf += 512) {
        if (d == RAM || d == RUN) {
            DRESULT rc=ram_write(d,sector,buf);
            if (rc != RES_OK) return rc;
        } else if (d == SD) {
            FATFS *fs = &volumes[SD];
            if (guards_sd() && fs->n_fats == 2) {
                DRESULT rc=RES_OK;
                if (primary_fat(fs,sector))
                    rc=read_fat_checked(fs,sector,swap_fat[0]);
                else
                    rc=check_data_fat(fs,sector);
                if (rc != RES_OK) return rc;
                LBA_t write_fat=primary_fat(fs,sector) ? sector :
                                sector >= fs->fsize && primary_fat(fs,sector-fs->fsize)
                                ? sector-fs->fsize : (LBA_t)-1;
                if (write_fat != (LBA_t)-1) {
                    for (unsigned j=0;j<2;++j)
                        if (verified_fat[j] == write_fat) verified_fat[j]=(LBA_t)-1;
                }
            }
            if (media_write(sector, buf)) {
                sd_error("write", sector);
                sd_failed = 1;
                return RES_ERROR;
            }
        } else if (d == INTERNAL) {
            DRESULT rc=nv_overlay_write(sector,buf);
            if (rc != RES_OK) return rc;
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
    if (copy_busy() || guards_sd() || sd_volume_busy(SD))
        return -1;
#ifdef PIOS_NOR_BOOT
    crash_detach();
    kmsg_detach();
#endif
#ifdef __arm__
    if (volumes[SD].scan_entry) proc_storage_wake();
#endif
    f_mount(NULL, "1:", 0);
    int rc = media_close();
    capacity[SD] = 0;
    sd_failed = rc != 0;
    f_mount(&volumes[SD], "1:", 0);
    return rc;
}

static const char tmp_container_path[]="1:/tmp";
static const char tmp_owner_path[]="1:/tmp/OWNER.PIO";
static const char tmp_owner[]="PiOS temporary volume v1\r\n";

const char *tmp_sd_path(void) { return tmp_native[0] ? tmp_native : NULL; }
int tmp_mount_pending(void) { return tmp_scanning; }
int tmp_cleanup_pending(void) { return gc_running(); }

static int sd_volume_busy(unsigned drive)
{
#ifdef __arm__
    return fd_volume_busy(drive) || proc_exec_volume_busy(drive);
#else
    (void)drive;
    return 0;
#endif
}

static int ram_has_files(void)
{
    if (!ramdisk_bytes()) return 0;
    DIR dir;
    FRESULT fr=f_opendir(&dir,"0:/");
    if (fr) return fs_errno(fr);
    FILINFO entry;
    fr=f_readdir(&dir,&entry);
    FRESULT end=f_closedir(&dir);
    if (fr || end) return fs_errno(fr ? fr : end);
    return entry.fname[0] != 0;
}

static int tmp_check_owner(const char *owner, int creating)
{
    static FIL file;
    if (!creating) {
        FILINFO info;
        FRESULT st=f_stat(owner,&info);
        if (st) return st==FR_NO_FILE ? -EEXIST_ : fs_errno(st);
        if ((info.fattrib&(AM_DIR|AM_HID|AM_SYS|AM_RDO)) || info.altname[0] ||
            strcmp(info.fname,"OWNER.PIO")) return -EEXIST_;
    }
    FRESULT fr=f_open(&file,owner,creating ? FA_WRITE|FA_CREATE_NEW : FA_READ);
    if (fr) return !creating && fr == FR_NO_FILE ? -EEXIST_ : fs_errno(fr);
    UINT n=0;
    int err=0;
    if (creating) {
        fr=f_write(&file,tmp_owner,sizeof tmp_owner-1,&n);
        if (!fr && n != sizeof tmp_owner-1) err=-ENOSPC_;
    } else if (f_size(&file) == sizeof tmp_owner-1) {
        char text[sizeof tmp_owner-1];
        fr=f_read(&file,text,sizeof text,&n);
        if (!fr && (n != sizeof text || memcmp(text,tmp_owner,sizeof text))) err=-EEXIST_;
    } else {
        err=-EEXIST_;
    }
    FRESULT close=f_close(&file);
    return fr || close ? fs_errno(fr ? fr : close) : err;
}

static unsigned tmp_index(const char *name)
{
    if (strlen(name) != 8 || (name[0] != 'T' && name[0] != 't')) return 0;
    unsigned n=0;
    for (unsigned i=1;i<8;++i) {
        unsigned c=(unsigned char)name[i];
        if (c >= 'a' && c <= 'f') c-=('a'-'A');
        if (c >= '0' && c <= '9') c-='0';
        else if (c >= 'A' && c <= 'F') c-='A'-10;
        else return 0;
        n=(n<<4)|c;
    }
    return n+1;
}

#include "tmp_reaper.inc"

static int tmp_scan_end(int err)
{
    tmp_scanning=0;
    /* A full card must not strand recovery: keep RAM /tmp active while
     * attempting to collect previously marked sessions in the background. */
    if (err!=-ENOSPC_ || !gc_start()) {
        (void)f_closedir(&tmp_container);
        tmp_sd_guard=0;
    }
    if (err) klog("/tmp", "SD mount", errno_text(err));
#ifdef __arm__
    if (boot_tmp_pending) {
        boot_tmp_pending = 0;
        console_boot_result(-1, err ? "Mount" : "Cancelled", "/tmp");
    }
    proc_storage_wake();
#endif
    return err;
}

static int tmp_scan_step(void)
{
    FILINFO info;
    /* A directory may have thousands of old sessions. Keep its cursor
     * across scheduler turns rather than treating a work budget as ENOSPC. */
    for (unsigned budget = 16; budget; --budget) {
        FRESULT fr = f_readdir(&tmp_container, &info);
        if (fr) return tmp_scan_end(fs_errno(fr));
        if (info.fname[0]) {
            unsigned a = tmp_index(info.fname), b = tmp_index(info.altname);
            /* Reserve orphan marker numbers after interruption between
             * removing the expired directory and its companion file. */
            if (info.fname[0]=='M') { info.fname[0]='T'; a=tmp_index(info.fname); }
            if (a > tmp_next) tmp_next = a;
            if (b > tmp_next) tmp_next = b;
            continue;
        }
        /* Never replace the fallback after an app has opened/populated it
         * while we were scanning the card. */
        if (sd_volume_busy(RAM)) return tmp_scan_end(-EBUSY_);
        int err = ram_has_files();
        if (err) return tmp_scan_end(err > 0 ? -EBUSY_ : err);
        if (tmp_next > 0xfffffffu) return tmp_scan_end(-ENOSPC_);
        char path[sizeof tmp_native];
        sprintf(path, "%s/T%07X", tmp_container_path, tmp_next);
        fr = f_mkdir(path);
        if (fr) return tmp_scan_end(fr == FR_DENIED ? -ENOSPC_ : fs_errno(fr));
        fr = f_opendir(&tmp_session, path);
        if (fr) return tmp_scan_end(fs_errno(fr));
        fr=tmp_marker(tmp_next,tmp_session.obj.sclust,1);
        if (fr) {
            (void)f_closedir(&tmp_session);
            return tmp_scan_end(fr==FR_DENIED ? -ENOSPC_ : fs_errno(fr));
        }
        FATFS *fs=tmp_session.obj.fs;
        DWORD max=(32u*1024u*1024u)/(512u*fs->csize);
        DWORD share=(fs->n_fatent-2)/8;
        if (max>share) max=share;
        if (!max) max=1;
        fs->scratch_limit=max;
        fs->scratch_left=max-1; /* already allocated the session's root */
        fs->scratch_nreserve=0;
        fs->scratch_cursor=fs->last_clst;
        fs->scratch_remaining=fs->n_fatent-2;
        fs->scratch_root=tmp_session.obj.sclust;
        strcpy(tmp_native, path);
        f_mount(NULL, "0:", 0);
        for (unsigned i = 0; i < RAM_BLOCKS; ++i) ram_release(RAM,i);
        f_mount(&volumes[RAM], "0:", 0);
        klog("/tmp", "SD", path + 2);
#ifdef __arm__
        if (boot_tmp_pending) {
            boot_tmp_pending = 0;
            console_boot_result(0, "Mounted", "/tmp");
        }
#endif
        if (repo_enabled()) { repo_restore(); }
        /* The userspace dependency includes the restored /bin bindings,
         * not merely completion of directory enumeration. */
        tmp_scanning = 0;
        (void)gc_start();
#ifdef __arm__
        proc_storage_wake();
#endif
        return 0;
    }
    return 1;
}

/* The automatic call is made before userspace runs. Later mounts are
 * explicit, and refuse to hide a populated or referenced RAM disk. */
__attribute__((noinline,used)) int tmp_mount_sd(void)
{
    if (tmp_native[0]) return sd_failed ? -EIO_ : 0;
    if (tmp_scanning) return 1;
    if (gc_running()) return -EBUSY_;
    if (copy_busy() || sd_volume_busy(RAM)) return -EBUSY_;
    int err=ram_has_files();
    if (err) return err > 0 ? -EBUSY_ : err;
    err=sd_health("/tmp");
    if (err) return err;
    tmp_sd_guard=1;

    FILINFO info;
    FRESULT fr=f_stat(tmp_container_path,&info);
    int creating=fr == FR_NO_FILE;
    /* Keep legacy package paths usable across rollback. Only move a
     * recognized session container when there is no package store. */
    if (creating) {
        fr=f_stat("1:/PIOS-TMP",&info);
        if (!fr && (info.fattrib & AM_DIR) && !info.altname[0] &&
            !strcmp(info.fname,"PIOS-TMP")) {
            err=tmp_check_owner("1:/PIOS-TMP/OWNER.PIO",0);
            if (err && err!=-EEXIST_) goto fail;
            if (!err) {
                fr=f_stat("1:/PIOS-TMP/PKG",&info);
                if (fr==FR_NO_FILE) {
                    fr=f_rename("1:/PIOS-TMP",tmp_container_path);
                    if (fr) { err=fs_errno(fr); goto fail; }
                    creating=0;
                    fr=f_stat(tmp_container_path,&info);
                    if (fr) { err=fs_errno(fr); goto fail; }
                } else if (fr) { err=fs_errno(fr); goto fail; }
            }
        } else if (fr && fr!=FR_NO_FILE) { err=fs_errno(fr); goto fail; }
    }
    if (creating) {
        fr=f_mkdir(tmp_container_path);
        if (fr == FR_DENIED) { err=-ENOSPC_; goto fail; }
    } else if (!fr && (!(info.fattrib & AM_DIR) || (strcmp(info.fname,"tmp") && strcmp(info.fname,"TMP")) ||
                       (info.altname[0] && strcmp(info.altname,"TMP")))) {
        /* Accept our short name only, never a different long name that
         * happens to have this short-name alias. */
        err=-EEXIST_;
        goto fail;
    }
    if (fr) { err=fs_errno(fr); goto fail; }
    err=tmp_check_owner(tmp_owner_path,creating);
    if (err) goto fail;
    fr=f_opendir(&tmp_container,tmp_container_path);
    if (fr) { err=fs_errno(fr); goto fail; }

    tmp_next = 0;
    tmp_scanning = 1;
    err = tmp_scan_step();
    if (err > 0) klog("/tmp", "SD scan", "pending");
#ifdef __arm__
    if (err > 0 && console_boot_initializing()) boot_tmp_pending = 1;
#endif
    return err;

fail:
    tmp_sd_guard = 0;
    klog("/tmp", "SD mount", err == -EEXIST_ ? "foreign tmp directory" : errno_text(err));
    return err;
}

int tmp_umount(void)
{
    if (tmp_scanning) {
        tmp_scan_end(0);
        klog("/tmp", "SD scan", "cancelled");
        return 0;
    }
    if (!tmp_native[0]) { gc_stop(); return 0; }
    if (copy_busy() || sd_volume_busy(SD)) return -EBUSY_;
    if (bin_tmp_detach()) return -EBUSY_;
    repo_detach();
    gc_stop();
    (void)f_closedir(&tmp_session);
    (void)f_closedir(&tmp_container);
    volumes[SD].scratch_root=volumes[SD].scratch_left=volumes[SD].scratch_limit=0;
    tmp_native[0]=0;
    tmp_sd_guard=0;
    klog("/tmp","mount","RAM fallback");
    return 0;
}

static void size_text(char *out, unsigned sectors);

void mount_status(char *out)
{
    static const char *const kinds[] = {"unmounted", "FAT12", "FAT16", "FAT32"};
    static const char *const paths[] = {"/tmp", "/", "/internal", "/stock", "/run"};
    const char *source[] = {tmp_scanning ? "SD scan pending" : "sparse RAM", platform == VITA_BOARD ? "card" : "image", "RAM overlay",
                            platform == VITA_BOARD ? "NV ro" : "backup ro", "sparse RAM"};
    *out = 0;
    for (unsigned i = 0; i < FF_VOLUMES; i++) {
        unsigned type = volumes[i].fs_type;
        if (i == RAM && tmp_native[0]) {
            FATFS *sd=&volumes[SD];
            unsigned sd_type=sd->fs_type;
            char used[16],cap[16];
            size_text(used,(sd->scratch_limit-sd->scratch_left)*sd->csize);
            size_text(cap,sd->scratch_limit*sd->csize);
            snprintf(out,MSG,"/tmp %s (/sd%s) quota=%s/%s",
                     sd_failed ? "I/O fault" : sd_type < 4 ? kinds[sd_type] : "unsupported",
                     tmp_native+2,used,cap);
            continue;
        }
        const char *state = i == SD && sd_failed ? "I/O fault"
                            : type < 4           ? kinds[type]
                                                 : "unsupported";
        size_t n=strlen(out);
        snprintf(out+n,MSG-n,"%s%s %s (%s)",i ? "\n" : "",paths[i],state,source[i]);
    }
}

/* Count a FAT32 sector per scheduler round on hardware. Use a separate
 * buffer so lookups and the FAT window can run between reads. */
void disk_scan_tick(void)
{
    if (tmp_scanning && !copy_busy()) {
        tmp_scan_step();
        return;
    }
    if (gc_running() && !copy_busy()) gc_step();
    FATFS *fs = &volumes[SD];
    if (!sd_failed && !fs->wflag && fs->scratch_root && fs->scratch_remaining && fs->scratch_nreserve<9 && !copy_busy())
        (void)f_scratch_reserve(fs,32);
    if (!fs->scan_entry)
        return;
    unsigned budget = platform == VITA_BOARD ? 1 : 16;
    while (budget--) {
        LBA_t sector = fs->fatbase + fs->scan_entry / 128;
        if (sd_failed || fs->fs_type != FS_FAT32 ||
            disk_read(SD, scan_buf, sector, 1) != RES_OK) {
            fs->scan_entry = 0;
            klog("sd","scan","read failed");
#ifdef __arm__
            proc_storage_wake();
#endif
            return;
        }
        /* Still check the mirrors, but count any unflushed entries using
         * the same view as put_fat. No window eviction or write for df. */
        const BYTE *data = fs->wflag && fs->winsect == sector ? fs->win : scan_buf;
        do {
            const BYTE *p = data + 4 * (fs->scan_entry % 128);
            if (!(p[0] | p[1] | p[2] | (p[3] & 15)))
                ++fs->scan_free;
            ++fs->scan_entry;
        } while (fs->scan_entry % 128 && fs->scan_entry < fs->n_fatent);
        if (fs->scan_entry == fs->n_fatent) {
            fs->free_clst = fs->scan_free;
            fs->free_verified = 1;
            fs->scan_entry = 0;
            klog("sd","scan","ready");
#ifdef __arm__
            proc_storage_wake();
#endif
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

int disk_report(char *out, unsigned mode)
{
    /* A blocked syscall may restart on other wakeups. Leave the window
     * alone until the count is done, even with several waiters. */
    FATFS *card = &volumes[SD];
    if (mode != 2 && card->scan_entry && !sd_failed) {
        sprintf(out, "SD scan %u/%u", (unsigned)card->scan_entry-2, (unsigned)card->n_fatent-2);
        return 1;
    }
    static const char *const paths[] = {"/tmp", "/", "/internal", "/stock", "/run"};
    static const char *const names[] = {"ram0", "mmcblk0", "nv-cow", "nv-ro", "run0"};
    fs_init();
    strcpy(out, mode == 2 ? "NAME SIZE MOUNT" :
                mode == 1 ? "FS Size Used Free" : "FS Total Used Free (512B)");
    for (unsigned d = 0; d < FF_VOLUMES; ++d) {
        if (mode != 2 && d == RAM && tmp_native[0]) continue; /* same capacity as /sd */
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
                !capacity[d] ? "ENODEV" : d == SD && tmp_native[0] ? "/,/tmp"
                : volumes[d].fs_type ? paths[d] : "-";
            sprintf(row, "\n%s %s %s", names[d], size, state);
            continue;
        }
        FATFS *fs;
        DWORD available;
        // Recount once on the first df after mount, even with stale FAT32
        // FSInfo. Normal writes can still maintain the on-disk summary.
        FRESULT rc = FR_OK;
        if (d == SD && !volumes[d].free_verified) {
            DIR root;
            rc = f_opendir(&root, id);
            if (!rc) {
                f_closedir(&root);
                if (card->fs_type == FS_FAT32 && platform != NATIVE_SIM) {
                    card->scan_entry = 2;
                    card->scan_free = 0;
                    klog("sd","scan","start");
                    sprintf(out, "SD scan 0/%u", (unsigned)card->n_fatent-2);
                    return 1;
                }
                card->free_clst = 0xffffffffu;
            }
        }
        if (!rc)
            rc = f_getfree(id, &available, &fs);
        if (!rc && d == SD)
            fs->free_verified = 1;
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
    return 0;
}
