/* Kernel log file on a real FAT volume, including FatFs file locking. */
#define PIOS_NOR_BOOT
#include "kernel/log.c"
#include "kernel/kmsg.c"
#include <assert.h>
#include <stdlib.h>
#include "vendor/fatfs/diskio.h"

unsigned uptime_ms, kernel_release=0xc0010101u;
static unsigned char *disk;
static unsigned sectors, busy, full;
int sd_health(const char *s) { (void)s; return 0; }
int swap_busy(void) { return busy; }
void crash_mark(unsigned a,unsigned b) { (void)a; (void)b; }
DWORD get_fattime(void) { return 0; }
DSTATUS disk_status(BYTE d) { return d==1 ? 0 : STA_NOINIT; }
DSTATUS disk_initialize(BYTE d) { return disk_status(d); }
DRESULT disk_read(BYTE d,BYTE *p,LBA_t s,UINT n)
{
    assert(d==1 && s+n<=sectors);
    memcpy(p,disk+s*512,n*512);
    return RES_OK;
}
DRESULT disk_write(BYTE d,const BYTE *p,LBA_t s,UINT n)
{
    assert(d==1 && s+n<=sectors);
    if (full) return RES_ERROR;
    memcpy(disk+s*512,p,n*512);
    return RES_OK;
}
DRESULT disk_ioctl(BYTE d,BYTE c,void *p) { (void)d; (void)c; (void)p; return RES_OK; }

static char text[300*1024];
static unsigned slurp(const char *name)
{
    FIL f;
    UINT n=0;
    if (f_open(&f,name,FA_READ)) return 0;
    assert(!f_read(&f,text,sizeof text-1,&n) && !f_close(&f));
    text[n]=0;
    return n;
}
static unsigned number;
static void emit(unsigned n)
{
    char line[40];
    while (n--) {
        snprintf(line,sizeof line,"%u test event OK",number++);
        log_commit(line);
    }
}

int main(int argc,char **argv)
{
    FATFS fs;
    assert(argc==2);
    FILE *in=fopen(argv[1],"rb");
    assert(in && !fseek(in,0,SEEK_END));
    sectors=ftell(in)/512;
    disk=malloc(sectors*512);
    rewind(in);
    assert(disk && fread(disk,512,sectors,in)==sectors && !fclose(in));
    assert(!f_mount(&fs,"1:",1));

    emit(3); /* Lines from before the card was ready. */
    kmsg_init(0);
    slurp(path);
    assert(!strcmp(text,"--- boot, kernel 1.1.1 ---\n0 test event OK\n1 test event OK\n2 test event OK\n"));
    assert(kmsg_filed()==3);

    emit(1);
    kmsg_tick(4999); assert(kmsg_filed()==3);
    busy=1; kmsg_tick(5000); assert(kmsg_filed()==3);
    busy=0; kmsg_tick(5000); assert(kmsg_filed()==4);
    emit(32); /* Half the ring: do not wait five seconds. */
    kmsg_tick(5100); assert(kmsg_filed()==4);
    kmsg_tick(5250); assert(kmsg_filed()==36);

    /* A reader defers the append. Overwritten lines are reported. */
    FIL reader;
    assert(!f_open(&reader,path,FA_READ));
    emit(70);
    kmsg_tick(10250); assert(active && kmsg_filed()==36);
    assert(!f_close(&reader));
    kmsg_tick(15250); assert(kmsg_filed()==106);
    slurp(path);
    assert(strstr(text,"35 test event OK\n--- 6 lines lost ---\n42 test event OK\n"));

    /* Rotation keeps one older generation and every line across the seam. */
    while (!slurp(old)) { emit(32); kmsg_flush(); }
    assert(strlen(text)>=KMSG_CAP && strlen(text)<KMSG_CAP+4096);
    char want[40];
    char *tail=text+strlen(text)-1;
    while (tail>text && tail[-1]!='\n') tail--;
    snprintf(want,sizeof want,"%u test event OK\n",atoi(tail)+1);
    slurp(path);
    assert(!strncmp(text,want,strlen(want)));

    /* A reader on the older file postpones the next rotation only. */
    assert(!f_open(&reader,old,FA_READ));
    for (unsigned i=0;i<500;i++) { emit(32); kmsg_flush(); }
    assert(active && slurp(path)>KMSG_CAP);
    assert(!f_close(&reader));
    emit(1); kmsg_flush();
    assert(slurp(path)<100 && slurp(old)>KMSG_CAP);

    unsigned before=kmsg_filed();
    emit(1);
    full=1; kmsg_flush();
    assert(!active && kmsg_filed()==before);
    puts("PASS kernel.log: early lines, batching, reader lock, lost lines, rotation, write failure");
}
