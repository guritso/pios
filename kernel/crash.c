/* NOR kernel flight recorder. Exception paths never allocate or touch FatFs. */
#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "pios/swap.h"
#include "pios/crash.h"
#include "boot/vita/board.h"

int watchdog_refresh(void);
enum { RUNNING=1, POWER_OFF, REBOOT, FAULT, MAGIC=0x43525331 };
struct breadcrumb {
    unsigned magic, release, ms, phase, pid, state, check, reserved;
    struct trapframe frame;
    unsigned frame_check;
};
_Static_assert(sizeof(struct breadcrumb)<=256,"handoff overflow");
#ifdef CRASH_TEST
static struct breadcrumb memory;
#define saved (&memory)
#else
/* Above the loader timing record, at the low end of the boot stack. */
#define saved ((struct breadcrumb *)0x143b0100u)
#endif
static struct breadcrumb last;
static unsigned recorder_armed, feed_ms, dump_ms, serial, feed_failed, phase, pid;
static unsigned checksum(const void *data,unsigned size)
{
    const unsigned char *p=data;
    unsigned h=2166136261u;
    while (size--) h=(h^*p++)*16777619u;
    return h;
}

#ifndef CRASH_TEST
__attribute__((target("arm"),noinline))
#endif
static void clean(unsigned bytes)
{
#ifndef CRASH_TEST
    for (unsigned i=0;i<bytes;i+=32)
        __asm__ volatile("mcr p15,0,%0,c7,c10,1"::"r"((uintptr_t)saved+i):"memory");
    __asm__ volatile("mcr p15,0,%0,c7,c10,4"::"r"(0):"memory");
#else
    (void)bytes;
#endif
}

static unsigned stamp(const struct breadcrumb *p)
{
    return p->magic ^ p->release ^ p->ms ^ p->phase ^ p->pid ^ p->state ^ 0xc52aa091u;
}

static void record(unsigned state)
{
    saved->magic=MAGIC;
    saved->release=kernel_release;
    saved->ms=uptime_ms;
    saved->phase=phase;
    saved->pid=pid;
    saved->state=state;
    saved->check=stamp(saved);
    clean(32);
}

void crash_mark(unsigned where,unsigned who)
{
    if (!recorder_armed) return;
    phase=where;
    pid=who;
    record(RUNNING);
}

void crash_fault(const struct trapframe *tf,unsigned who)
{
    if (!recorder_armed) return;
    pid=who;
    saved->frame=*tf;
    saved->frame_check=checksum(tf,sizeof *tf);
    clean(sizeof *saved);
    record(FAULT);
    /* The interrupted kernel stack is untrusted. Let the armed WDT reset. */
    for (;;) {}
}

/* Keep the last boot immutable and alternate two other snapshots. */
enum { LINES=32, FILE_MAGIC=0x31474c4b };
struct snapshot {
    unsigned magic, generation, release, ms, state, count;
    char lines[LINES][88];
    unsigned check;
};
static struct snapshot prior, buf;
static FIL file;
static const char *const paths[]={
    "1:/var/log/kmsg0.bin","1:/var/log/kmsg1.bin","1:/var/log/kmsg2.bin"
};
static unsigned next, keep, generation, available;

static int valid(const struct snapshot *s)
{
    if (s->magic!=FILE_MAGIC || s->count>LINES || s->state<RUNNING ||
        s->state>REBOOT || s->check!=checksum(s,sizeof *s-sizeof s->check)) return 0;
    for (unsigned i=0;i<s->count;i++)
        for (unsigned j=0;j<88;j++) {
            unsigned char c=s->lines[i][j];
            if (!c) break;
            if (c<32 || c>126 || j==87) return 0;
        }
    return 1;
}

static int load(void)
{
    if (sd_health("kmsg")) return -1;
    FRESULT rc=f_mkdir("1:/var");
    if (rc && rc!=FR_EXIST) return -1;
    rc=f_mkdir("1:/var/log");
    if (rc && rc!=FR_EXIST) return -1;
    keep=3;
    for (unsigned i=0;i<3;i++) {
        rc=f_open(&file,paths[i],FA_READ);
        if (rc==FR_NO_FILE) continue;
        if (rc) return -1;
        UINT n=0;
        unsigned size=f_size(&file);
        rc=f_read(&file,&buf,sizeof buf,&n);
        if (f_close(&file) || rc) return -1;
        if (size>sizeof buf || n<4 || buf.magic!=FILE_MAGIC) return -1;
        if (n==sizeof buf && valid(&buf) &&
            (keep==3 || (int32_t)(buf.generation-prior.generation)>0)) {
            prior=buf;
            keep=i;
        }
    }
    generation=prior.generation;
    next=keep==0 ? 1 : 0;
    return 0;
}

static void snapshot(unsigned state)
{
    if (!available) return;
    serial=log_sequence();
    memset(&buf,0,sizeof buf);
    buf.magic=FILE_MAGIC;
    buf.generation=++generation;
    buf.release=kernel_release;
    buf.ms=uptime_ms;
    buf.state=state;
    buf.count=log_tail(buf.lines,LINES);
    buf.check=checksum(&buf,sizeof buf-sizeof buf.check);
    if (f_open(&file,paths[next],FA_READ|FA_WRITE|FA_OPEN_ALWAYS)) goto fail;
    unsigned magic=0;
    UINT n=0;
    int ok=!f_size(&file) || (f_size(&file)<=sizeof buf &&
        !f_read(&file,&magic,sizeof magic,&n) && n==sizeof magic &&
        magic==FILE_MAGIC && !f_lseek(&file,0));
    if (ok) ok=!f_write(&file,&buf,sizeof buf,&n) && n==sizeof buf;
    if (f_close(&file) || !ok) goto fail;
    do next=(next+1)%3; while (next==keep);
    return;
fail:
    available=0;
    klog("kmsg","snapshot","failed");
}

static const char *reason(unsigned state)
{
    switch (state) {
    case RUNNING: return "unclean (cause unknown)";
    case POWER_OFF: return "poweroff requested";
    case REBOOT: return "reboot requested";
    case FAULT: return "kernel exception";
    default: return "unknown";
    }
}

void crash_init(void)
{
    if (saved->magic==MAGIC && saved->check==stamp(saved) &&
        saved->state>=RUNNING && saved->state<=FAULT && saved->phase<=TRACE_LIVE &&
        (saved->state!=FAULT || saved->frame_check==checksum(&saved->frame,sizeof saved->frame)))
        last=*saved;
    saved->magic=0;
    clean(32);
    available=!load();
    if (!available) klog("kmsg","SD","unavailable");
    klog("boot","last",reason(last.state ? last.state : prior.state));
    recorder_armed=!boot_watchdog(1);
    klog("watchdog","runtime",recorder_armed ? "60s" : "failed");
    crash_mark(TRACE_LOG,0);
    feed_ms=dump_ms=uptime_ms;
    snapshot(RUNNING);
}

void crash_tick(unsigned now)
{
    if (recorder_armed && now-feed_ms>=5000) {
        if (watchdog_refresh()) {
            if (!feed_failed) klog("watchdog","refresh","failed");
            feed_failed=1;
        } else feed_failed=0;
        feed_ms=now;
    }
    if (available && now-dump_ms>=15000 && serial!=log_sequence() && !swap_busy()) {
        dump_ms=now;
        crash_mark(TRACE_LOG,0);
        snapshot(RUNNING);
    }
}

void crash_detach(void) { available=0; }

void crash_stop(int mode)
{
    unsigned state=mode==2 ? REBOOT : POWER_OFF;
    snapshot(state);
    if (recorder_armed) {
        record(state);
        if (boot_watchdog(0)) klog("watchdog","stop","failed");
        recorder_armed=0;
    }
}

int crash_read(const char *arg,char *out)
{
    unsigned i=0;
    if (!*arg) return -EINVAL_;
    while (*arg) {
        unsigned d=*arg++-'0';
        if (d>9 || i>100) return -EINVAL_;
        i=10*i+d;
    }
    if (!prior.magic && !last.magic) return -ENODATA_;
    if (!i) {
        if (prior.magic) snprintf(out,MSG,"Last SD snapshot: release=%u ms=%u %s",
            prior.release,prior.ms,reason(prior.state));
        else strcpy(out,"No SD snapshot");
        return 0;
    }
    if (i<=prior.count) { strcpy(out,prior.lines[i-1]); return 0; }
    i-=prior.count+1;
    if (!last.magic) return -ENODATA_;
    if (!i) {
        static const char *const names[]={"storage/services","proc","sshd","kmsg","sshd-stack","update"};
        const char *name=last.phase<TASK_COUNT ? tasks[last.phase].name : names[last.phase-TASK_COUNT];
        snprintf(out,MSG,"Retained RAM: release=%u ms=%u %s last=%s pid=%u",
                 last.release,last.ms,reason(last.state),name,last.pid);
        return 0;
    }
    if (last.state!=FAULT) return -ENODATA_;
    struct trapframe *f=&last.frame;
    if (i==1) snprintf(out,MSG,"trap=%u pc=%x sp=%x lr=%x cpsr=%x fsr=%x far=%x",
        f->kind,f->pc,f->sp_usr,f->lr_usr,f->cpsr,f->fsr,f->far);
    else if (i<=5) {
        unsigned r=(i-2)*4;
        if (r==12) snprintf(out,MSG,"r12=%x",f->r[12]);
        else snprintf(out,MSG,"r%u-r%u %x %x %x %x",r,r+3,f->r[r],f->r[r+1],f->r[r+2],f->r[r+3]);
    } else return -ENODATA_;
    return 0;
}
