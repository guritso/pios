/* Drive the actual recorder against a fault-injectable, three-file volume. */
#define CRASH_TEST
#define PIOS_NOR_BOOT
#include "kernel/crash.c"
#include <assert.h>

unsigned uptime_ms, kernel_release=17;
struct task tasks[TASK_COUNT];
static unsigned misses, sequence, feeds, busy, absent, stopped, torn, index_now;
static struct snapshot disk[3];
static unsigned lengths[3];

int boot_watchdog(int on) { stopped=!on; return 0; }
int watchdog_refresh(void) { feeds++; return 0; }
int sd_health(const char *origin) { (void)origin; return absent; }
int swap_busy(void) { return busy; }
void klog(const char *a,const char *b,const char *c)
{
    (void)a; (void)b; (void)c;
    sequence++;
}
unsigned log_sequence(void) { return sequence; }
unsigned log_tail(char (*out)[88],unsigned n)
{
    assert(n>0);
    snprintf(out[0],88,"event %u",sequence);
    return 1;
}
FRESULT f_mkdir(const TCHAR *p) { (void)p; return FR_EXIST; }
FRESULT f_open(FIL *f,const TCHAR *p,BYTE mode)
{
    for(index_now=0;index_now<3;index_now++)
        if (!strcmp(p,paths[index_now])) break;
    assert(index_now<3);
    f->fptr=0;
    f->obj.objsize=lengths[index_now];
    return f_size(f) || (mode & FA_OPEN_ALWAYS) ? FR_OK : FR_NO_FILE;
}
FRESULT f_close(FIL *f) { (void)f; return FR_OK; }
FRESULT f_lseek(FIL *f,FSIZE_t pos) { f->fptr=pos; return FR_OK; }
FRESULT f_read(FIL *f,void *p,UINT n,UINT *got)
{
    assert(!f->fptr);
    *got=n<f_size(f) ? n : f_size(f);
    memcpy(p,&disk[index_now],*got);
    f->fptr=*got;
    return FR_OK;
}
FRESULT f_write(FIL *f,const void *p,UINT n,UINT *got)
{
    assert(!f->fptr && n==sizeof buf);
    *got=torn ? 100 : n;
    memcpy(&disk[index_now],p,*got);
    lengths[index_now]=*got;
    if (torn) misses++;
    return FR_OK;
}

static void restart(void)
{
    prior=(struct snapshot){0};
    last=(struct breadcrumb){0};
    uptime_ms=0;
    recorder_armed=0;
    crash_init();
}
int main(void)
{
    char line[MSG];
    restart();
    assert(crash_read("0",line)==-ENODATA_ && recorder_armed && available);
    unsigned a=generation;
    crash_tick(4999);
    assert(!feeds);
    crash_tick(5000);
    assert(feeds==1);
    sequence++;
    busy=1;
    crash_tick(15000);
    assert(generation==a);
    busy=0;
    crash_tick(15001);
    assert(generation==a+1);
    uptime_ms=16000;
    crash_mark(TRACE_PROC,27);
    restart();
    assert(prior.generation==a+1);
    assert(!crash_read("0",line) && strstr(line,"unclean"));
    assert(!crash_read("2",line) && strstr(line,"pid=27"));
    assert(crash_read("3",line)==-ENODATA_);
    assert(crash_read("bad",line)==-EINVAL_);
    unsigned good=generation;
    torn=1;
    sequence++;
    crash_tick(17000);
    assert(!available && misses==1);
    torn=0;
    saved->check^=1;
    restart();
    assert(prior.generation==good && !last.magic);
    crash_stop(2);
    assert(stopped && !recorder_armed);
    restart();
    assert(!crash_read("0",line) && strstr(line,"reboot requested"));
    crash_stop(1);
    restart();
    assert(prior.state==POWER_OFF);
    saved->frame.pc=0x14012340;
    saved->frame_check=checksum(&saved->frame,sizeof saved->frame);
    record(FAULT);
    absent=1;
    restart();
    assert(!available && recorder_armed && last.state==FAULT);
    assert(!crash_read("2",line) && strstr(line,"pc=14012340"));
    saved->frame.pc++;
    record(FAULT);
    restart();
    assert(!last.magic);
    absent=0;
    disk[1].magic=0;
    lengths[1]=100;
    restart();
    assert(!available && !disk[1].magic);
    puts("PASS crash records: watchdog feed, rotation, swap, torn I/O, reset, corrupt RAM, no SD, foreign file");
}
