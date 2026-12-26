/* Exercise the production backend using FatFs on a disposable regular
 * image, never a physical device. See tests/swap_store.sh. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "pios/swap.h"

volatile unsigned platform=NATIVE_SIM;
int copy_busy(void) { return 0; }
unsigned nv_open(void) { assert(0 && "swap touched NOR"); return 0; }
int nv_read(unsigned sector,unsigned char *data) { (void)sector; (void)data; assert(0); return -1; }
static const char *guard;
void klog(const char *p,const char *a,const char *b)
{
    if (!strcmp(p,"swap") && !strcmp(a,"SD guard")) guard=b;
}
DWORD get_fattime(void) { return 0x59a10000; }
static int damage;
static unsigned opens;
static unsigned fail_sector, failed;
int __real_media_write(unsigned sector, const unsigned char *data);
int __wrap_media_write(unsigned sector, const unsigned char *data)
{
    if (fail_sector && sector == fail_sector) {
        failed++;
        return -1;
    }
    return __real_media_write(sector, data);
}

static void mirror_error(void)
{
    fs_init();
    FIL f;
    assert(f_open(&f,"1:/MIRROR.BIN",FA_WRITE|FA_CREATE_NEW)==FR_OK);
    FATFS *fs=f.obj.fs;
    assert(fs->n_fats==2);
    fail_sector=fs->fatbase+fs->fsize;
    UINT done=0;
    assert(f_write(&f,"x",1,&done)==FR_OK && done==1);
    assert(f_sync(&f)==FR_DISK_ERR && failed==1 && fs->wflag);
    puts("FAT32 mirror write failure propagated, dirty window retained");
}

unsigned __real_media_open(void);
unsigned __wrap_media_open(void)
{
    opens++;
    return __real_media_open();
}
int __real_media_read(unsigned sector,unsigned char *data);
int __wrap_media_read(unsigned sector,unsigned char *data)
{
    int rc=__real_media_read(sector,data);
    if (!rc && damage) data[0]^=0x55;
    return rc;
}
static uint8_t in[4096],out[4096];
static unsigned stats[5];
static const char default_path[]="/sd/PIOS.SWP";

static void pattern(unsigned seed,unsigned lead)
{
    uint32_t r=915321u+seed;
    memset(in,(int)seed,sizeof in);
    for (unsigned i=0;i<lead;i++) {
        r^=r<<13;r^=r>>17;r^=r<<5;
        in[i]=(uint8_t)(r>>24);
    }
}

static void roundtrip(void)
{
    assert(!swap_enable_ram(256));
    assert(!swap_enable_sd(default_path,8192));
    assert(swap_is_enabled() && swap_sd_pinned());
    assert(!swap_enable_ram(256) && !swap_enable_sd("/sd/pios.swp",8192));
    assert(swap_enable_ram(128)==-EBUSY_);
    assert(swap_enable_sd("/sd/other.swp",8192)==-EBUSY_);
    assert(swap_enable_sd(default_path,4096)==-EBUSY_);
    swap_stats(stats);
    assert(!stats[0] && !stats[1] && stats[2]==256 && !stats[3] && stats[4]==8192);
    unsigned empty=swap_store(in);
    swap_stats(stats);
    assert(empty && stats[0]==4 && stats[1]>0 && stats[1]<=4 && !stats[3]);
    memset(out,0x7f,sizeof out);
    assert(!swap_load(empty,out) && !memcmp(in,out,sizeof in));
    assert(eject_sd()!=0 && swap_disable()==-EBUSY_);
    FIL ext;
    assert(f_open(&ext,"1:/pios.swp",FA_READ)==FR_LOCKED);
    assert(f_unlink("1:/PIOS.SWP")==FR_LOCKED);
    pattern(8,sizeof in);
    unsigned h=swap_store(in);
    assert(h);
    swap_stats(stats);
    assert(stats[0]==4 && stats[3]==4 && !swap_load(h,out) && !memcmp(in,out,sizeof in));
    damage=1;
    assert(swap_load(h,out)==-EIO_);
    swap_stats(stats); assert(stats[3]==4);
    assert(!swap_store(in));
    damage=0;
    assert(!swap_load(h,out) && !memcmp(in,out,sizeof in));
    swap_drop(h); swap_drop(empty);
    assert(swap_load(empty,out)==-EINVAL_);
    assert(!swap_disable() && !swap_is_enabled());
    /* A previous PiOS file is reusable. No stale slot becomes live. */
    assert(!swap_enable_ram(256) && !swap_enable_sd(default_path,8192));
    swap_stats(stats); assert(!stats[0] && !stats[3]);
    enum { N=280 };
    unsigned names[N];
    for (unsigned i=0; i<N; i++) {
        pattern(i,1340u+i%149);
        names[i]=swap_store(in);
        assert(names[i]);
    }
    swap_stats(stats);
    assert(stats[0] && stats[1]<=256 && stats[3] && stats[0]+stats[3]==4*N);
    for (unsigned i=N;i-->0;) {
        pattern(i,1340u+i%149);
        assert(!swap_load(names[i],out) && !memcmp(in,out,sizeof in));
        swap_drop(names[i]);
    }
    swap_stats(stats);
    assert(!stats[0] && !stats[1] && !stats[3]);
    assert(!swap_disable() && !eject_sd());
    puts("two-tier pressure, integrity, pin, reuse and accounting OK");
}

static void collision(void)
{
    FIL f;
    UINT n;
    fs_init();
    assert(f_open(&f,"1:/PIOS.SWP",FA_CREATE_NEW|FA_WRITE)==FR_OK);
    pattern(28,4096);
    assert(!f_write(&f,in,sizeof in,&n) && n==sizeof in && !f_close(&f));
    assert(swap_enable_sd(default_path,8192)==-EEXIST_ && !swap_is_enabled());
    assert(!swap_sd_path() && !swap_sd_pinned());
    assert(!f_open(&f,"1:/PIOS.SWP",FA_READ) && f_size(&f)==sizeof in);
    assert(!f_read(&f,out,sizeof out,&n) && n==sizeof out && !memcmp(in,out,sizeof in));
    assert(!f_close(&f) && !eject_sd());
    puts("foreign swap filename preserved");
}

static void full(void)
{
    assert(!swap_enable_sd(default_path,8192));
    FATFS *fs;
    DWORD free_cl;
    FIL filler;
    assert(!f_open(&filler,"1:/FILLER.BIN",FA_CREATE_NEW|FA_WRITE));
    assert(!f_getfree("1:",&free_cl,&fs));
    FSIZE_t size=free_cl*fs->csize*512u;
    assert(!f_lseek(&filler,size) && f_size(&filler)==size && !f_close(&filler));
    unsigned handles[32], count=0;
    while (count < 32) {
        pattern(count+315,4096);
        handles[count]=swap_store(in);
        if (!handles[count]) break;
        count++;
    }
    assert(count<32 && !swap_store(in));
    swap_stats(stats); assert(stats[3]==4*count && stats[4]==8192);
    for (unsigned j=0;j<count;j++) {
        pattern(j+315,4096);
        assert(!swap_load(handles[j],out) && !memcmp(in,out,sizeof in));
        swap_drop(handles[j]);
    }
    assert(!swap_disable());
    FILINFO fno;
    assert(!f_stat("1:/PIOS.SWP",&fno) && fno.fsize==512+4096*count);
    assert(!f_unlink("1:/FILLER.BIN") && !eject_sd());
    puts("ENOSPC has no live slot or partial page appended");
}

static void ram_only(void)
{
    assert(swap_enable_ram(0)==-EINVAL_ && swap_enable_ram(3)==-EINVAL_);
    assert(swap_enable_ram(5)==-EINVAL_ && swap_enable_ram(260)==-EINVAL_);
    assert(!swap_enable_ram(4) && !swap_sd_pinned() && !swap_sd_path());
    assert(swap_enable_ram(8)==-EBUSY_);
    unsigned h=swap_store(in);
    assert(h);
    swap_stats(stats); assert(stats[0]==4 && stats[1]<=4 && stats[2]==4);
    assert(!stats[3] && !stats[4]);
    pattern(14,4096);
    assert(!swap_store(in));
    assert(!eject_sd() && !opens);
    assert(swap_enable_sd("sd/file.swp",8192)==-EINVAL_ && !opens);
    assert(swap_enable_sd("/sd/../internal/flash",8192)==-EINVAL_ && !opens);
    assert(swap_enable_sd("/sd/",8192)==-EINVAL_ && !opens);
    assert(swap_enable_sd(default_path,8196)==-EINVAL_ && !opens);
    assert(swap_enable_sd(default_path,2)==-EINVAL_ && !opens);
    assert(swap_enable_sd(default_path,8192)==-ENODEV_ && opens==1);
    memset(in,0,sizeof in);
    assert(!swap_load(h,out) && !memcmp(in,out,sizeof in));
    swap_drop(h);
    assert(!swap_disable() && !swap_is_enabled());
    puts("RAM only, no access to FAT; still works after missing card");
}

static void sd_only(void)
{
    fs_init();
    assert(f_mkdir("1:/System")==FR_OK);
    assert(!swap_enable_sd("/sd/System/./Custom Swap.swp",8));
    assert(!strcmp(swap_sd_path(),"/sd/System/Custom Swap.swp"));
    assert(!swap_enable_sd("/sd/system/custom swap.swp",8));
    assert(swap_sd_pinned() && eject_sd()!=0);
    memset(in,0x5a,sizeof in);
    unsigned a=swap_store(in);
    unsigned b=swap_store(in);
    assert(a && b && a!=b && !swap_store(in));
    swap_stats(stats);
    assert(!stats[0] && !stats[1] && !stats[2] && stats[3]==8 && stats[4]==8);
    assert(!swap_load(a,out) && !memcmp(in,out,sizeof in));
    assert(!swap_load(b,out) && !memcmp(in,out,sizeof in));
    assert(!swap_enable_ram(4));
    unsigned c=swap_store(in);
    assert(c && c!=a && c!=b);
    swap_stats(stats); assert(stats[0]==4 && stats[1]<=4 && stats[2]==4 && stats[3]==8);
    assert(!swap_load(c,out) && !memcmp(in,out,sizeof in));
    swap_drop(a); swap_drop(b); swap_drop(c);
    assert(!swap_disable());
    /* A file created with a larger size remains safely reusable. */
    assert(!swap_enable_sd("/sd/System/Custom Swap.swp",4));
    swap_stats(stats); assert(!stats[3] && stats[4]==4);
    assert(!swap_disable() && !eject_sd());
    puts("user path, small capacities, SD only, then both tiers");
}

static void refuse(const char *which)
{
    assert(!swap_enable_ram(16));
    unsigned h=swap_store(in);
    assert(h);
    assert(swap_enable_sd(default_path,8192)==-EIO_);
    assert(swap_is_enabled() && !swap_sd_pinned() && !swap_sd_path());
    assert(!swap_load(h,out) && !memcmp(in,out,sizeof in));
    swap_stats(stats); assert(stats[0]==4 && stats[2]==16 && !stats[3] && !stats[4]);
    assert(guard && strstr(guard,which));
    swap_drop(h);
    assert(!swap_disable() && !eject_sd());
    printf("SD %s refused; RAM unaffected\n",which);
}

/* FAT16 stores 256 entries per sector. Fill clusters 2..255 so that both
 * allocating a new file and overwriting an existing slot can first touch
 * cluster 256, whose *mirror* the fixture corrupts after closing. */
static void prepare_late(int existing)
{
    fs_init();
    FIL filler;
    assert(!f_open(&filler,"1:/FILLER.BIN",FA_CREATE_NEW|FA_WRITE));
    FATFS *fs=filler.obj.fs;
    assert(fs->fs_type==FS_FAT16 && fs->n_fats==2);
    FSIZE_t bytes=254u*fs->csize*512u;
    assert(!f_lseek(&filler,bytes) && f_size(&filler)==bytes && !f_close(&filler));
    if (existing) {
        assert(!swap_enable_sd(default_path,4));
        pattern(41,4096);
        unsigned h=swap_store(in);
        assert(h);
        swap_drop(h);
        assert(!swap_disable());
        FIL swap;
        assert(!f_open(&swap,"1:/PIOS.SWP",FA_READ) && swap.obj.sclust==256);
        assert(!f_close(&swap));
    }
    assert(!eject_sd());
}

static void reject_late(int existing)
{
    assert(!swap_enable_ram(4));
    unsigned h=swap_store(in);
    assert(h);
    int rc=swap_enable_sd(default_path,4);
    if (existing) {
        assert(!rc); /* Header is in the first cluster, no FAT seek needed. */
        pattern(1001,4096);
        assert(!swap_store(in));
    } else {
        assert(rc==-EIO_);
    }
    assert(guard && strstr(guard,"copies differ"));
    memset(in,0,sizeof in);
    assert(!swap_load(h,out) && !memcmp(in,out,sizeof in));
    swap_stats(stats); assert(stats[0]==4 && !stats[3]);
    swap_drop(h);
    (void)swap_disable(); /* FAT object on a faulted SD may fail close. */
    assert(!swap_is_enabled() && !swap_sd_pinned() && !eject_sd());
    puts(existing ? "existing file: late FAT mismatch before data write"
                  : "new file: late FAT mismatch before allocation/data write");
}

#ifdef PIOS_TEST_DMA
#include "drivers/mmc/sd_ro.h"
/* Model delayed card completion, using the real image sectors selected by
 * FatFs. The independent MMIO suite exercises the ARM controller itself. */
static struct {
    unsigned lba, delay;
    int *status, fail;
    const uint8_t *src;
    uint8_t *dst;
} dma;
int media_submit(unsigned lba,unsigned count,const uint8_t *src,uint8_t *dst)
{
    assert(!dma.status && count==8 && !src!=!dst);
    dma.lba=lba; dma.src=src; dma.dst=dst; dma.delay=2;
    return SD_RO_PENDING;
}
void media_track(int *status)
{
    dma.status=status;
    *status=SD_RO_PENDING;
}
int media_poll(void)
{
    if (!dma.status) return 0;
    if (dma.delay) { --dma.delay; return SD_RO_PENDING; }
    int rc=dma.fail ? SD_RO_IO : 0;
    for (unsigned i=0;i<8 && !rc;i++)
        rc=dma.src ? media_write(dma.lba+i,dma.src+i*512)
                   : media_read(dma.lba+i,dma.dst+i*512);
    *dma.status=rc;
    dma.status=NULL;
    return rc;
}
int media_wait(void)
{
    int rc;
    do rc=media_poll(); while(rc==SD_RO_PENDING);
    return rc;
}
static void async_test(void)
{
    platform=VITA_BOARD;
    assert(!swap_enable_sd(default_path,8192));
    unsigned slots[8];
    for(unsigned i=0;i<8;i++) {
        pattern(i,sizeof in);
        slots[i]=swap_store(in);
        assert(slots[i] && !dma.status); /* growth via FatFs */
    }
    for(unsigned i=0;i<8;i++) swap_drop(slots[i]);
    for(unsigned i=0;i<8;i++) {
        pattern(20+i,sizeof in);
        slots[i]=swap_store(in);
        assert(slots[i] && dma.status && swap_busy());
        memset(in,0,sizeof in); /* original frame may be reused immediately */
        assert(!swap_load(slots[i],out));
        pattern(20+i,sizeof in);
        assert(!memcmp(in,out,sizeof in));
        assert(swap_busy() && !swap_busy());
    }
    for(unsigned i=8;i--;) {
        assert(swap_prefetch(slots[i]));
        assert(swap_busy() && swap_busy() && !swap_busy());
        assert(!swap_prefetch(slots[i]));
        pattern(20+i,sizeof in);
        assert(!swap_load(slots[i],out) && !memcmp(in,out,sizeof in));
        memset(out,0,sizeof out);
        assert(!swap_load(slots[i],out) && !memcmp(in,out,sizeof in));
        swap_drop(slots[i]);
    }
    unsigned h=swap_store(in);
    assert(h && dma.status);
    swap_drop(h);
    assert(!dma.status);
    dma.fail=1;
    assert(swap_store(in)==h && dma.status);
    assert(media_wait()<0 && !swap_busy());
    assert(!swap_store(in));
    assert(!swap_load(h,out) && !memcmp(in,out,sizeof in));
    swap_drop(h);
    (void)swap_disable();
    puts("Delayed swap DMA, frame reuse, readback, cancellation and failure retention PASS");
}
#endif

int main(int argc,char **argv)
{
    assert(argc==2);
#ifdef PIOS_TEST_DMA
    if (!strcmp(argv[1],"async")) { async_test(); return 0; }
#endif
    if (!strcmp(argv[1],"mirror")) mirror_error();
    else if (!strcmp(argv[1],"ok")) roundtrip();
    else if (!strcmp(argv[1],"collision")) collision();
    else if (!strcmp(argv[1],"full")) full();
    else if (!strcmp(argv[1],"ram")) ram_only();
    else if (!strcmp(argv[1],"sd")) sd_only();
    else if (!strcmp(argv[1],"prepare-new")) prepare_late(0);
    else if (!strcmp(argv[1],"prepare-existing")) prepare_late(1);
    else if (!strcmp(argv[1],"reject-new")) reject_late(0);
    else if (!strcmp(argv[1],"reject-existing")) reject_late(1);
    else {
        assert(!strcmp(argv[1],"dirty") || !strcmp(argv[1],"I/O flag") ||
               !strcmp(argv[1],"copies differ"));
        refuse(argv[1]);
    }
    return 0;
}
