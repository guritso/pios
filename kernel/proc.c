#include "pios/bootctl.h"
#include "pios/release.h"
#ifdef PIOS_NOR_BOOT
unsigned kernel_release;
#endif
#include "pios/battery.h"
#define PIOS_DISPLAY_DRIVER
#include "pios/memory.h"
#include "pios/display.h"
#define PIOS_OVERLAY_DRIVER
#include "pios/overlay.h"
#define PIOS_INPUT_DRIVER
#include "pios/input.h"
#ifdef PIOS_PAN
#include "pan.h"
#include "pios/service.h"
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#include "pios/mic.h"
#define PIOS_VIDEO_DRIVER
#include "pios/video.h"
#include "drivers/media/radio.h"
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pios.h"
#include "pios/crash.h"
#define PIOS_SIM_DRIVER
#include "pios/sim.h"
#include "pios/light.h"
#include "drivers/input/keylight.h"
#include "drivers/power/vibrator.h"
#include "drivers/video/idle.h"
#include "pios/bin.h"
#include "crypto/monocypher.h"
#include "pios/net.h"
#include "pios/fd.h"
#include "drivers/tty/pty.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "pios/account.h"
#include "drivers/video/windows.h"
#include "pios/storage.h"
#include "pios/swap.h"
#include "drivers/rtc/rtc.h"
#ifndef PIOS_PAN
#include "net/bluetooth/channel.h"
#endif

void arch_sched_enter(struct trapframe *tf);
void arch_sched_leave(void) __attribute__((noreturn));

extern const unsigned sh_elf_len;

int vfs_lookup(const char *base, const char *in, char *rooted, char *native);

static struct proc *procs, *proc_tail;
static unsigned proc_count;
static struct proc *current;
static unsigned slice_started;
static int dispatch_after;
static int dispatch_tty = -1;
/* Real network tickets occupy the low half; deferred CPU jobs use the high half. */
static uint32_t deferred_sequence;
static int next_pid = 1;

/* Single CPU, no idle thread. Time charged to a dispatched process includes
 * synchronous system calls. The rest includes polling and kernel work. */
extern uint32_t sys_timer_ms(void);
static unsigned dispatch_ms, process_ms;
static int accounting_kernel;
/* Only rows that fit in the previous wire reply need a baseline. */
enum { CPU_ROWS = MSG / 8 };
struct cpu_row { int pid; unsigned ms; };
struct cpu_sample {
    unsigned when, total, count;
    int valid;
    struct cpu_row rows[CPU_ROWS];
};
static struct ttybuf *find_tty(int tty);
static int ptm_owner_of(int tty, int session);
/* Resolve the actual login origin, including nested owned PTYs. Environment
 * variables and a numeric pts ID never grant local-console authority. */
static int tty_session_origin(const struct proc *p)
{
    if (!p || !find_tty(p->tty)) return -1;
    int tty = p->tty;
    for (unsigned i = 0; p && i < proc_count; i++) {
        if (p->tty != tty) return -1;
        if (!p->ppid) return p->is_shell ? tty : -1;
        int owner = ptm_owner_of(tty, p->pid);
        if (owner && owner == p->ppid) {
            p = proc_by_pid(owner);
            if (p) tty = p->tty;
            continue;
        }
        p = proc_by_pid(p->ppid);
    }
    return -1;
}
int tty_device_access(const struct proc *p) { return tty_session_origin(p)>=0; }
int tty_local_control(const struct proc *p)
{ return tty_vt_number(tty_session_origin(p))!=0; }

static struct cpu_sample *tty_sample(int tty);
static unsigned resident_pages(const struct proc *p);

static unsigned cpu_now(void) { return platform == VITA_BOARD ? sys_timer_ms() : uptime_ms; }

static void charge_cpu(unsigned now)
{
    if (current) {
        unsigned delta = now - dispatch_ms;
        current->cpu_ms += delta;
        if (accounting_kernel) current->cpu_system_ms += delta;
        process_ms += delta;
    }
    dispatch_ms = now;
}

static void switch_current(struct proc *next)
{
    charge_cpu(cpu_now());
    current = next;
    accounting_kernel = 1;
    if (next)
        dispatch_after = next->pid;
}

int display_owner_cpu(int pid, unsigned *ms)
{
    struct proc *p = pid > 0 ? proc_by_pid(pid) : NULL;
    if (platform != VITA_BOARD || !p)
        return 0;
    charge_cpu(cpu_now());
    *ms = p->cpu_ms;
    return 1;
}

/* Per-terminal windows prevent one top from resetting the other. */
static void cpu_report(int tty, char *out)
{
    unsigned now = cpu_now();
    charge_cpu(now);
    struct cpu_sample *sample = tty_sample(tty);
    unsigned dt = now - sample->when;
    unsigned busy = process_ms - sample->total;
    int valid = sample->valid && dt >= 100 && dt <= 3600000 && busy <= dt;
    if (platform != VITA_BOARD)
        strcpy(out, "CPU unavailable (emu)");
    else if (!valid)
        strcpy(out, "CPU sampling");
    else {
        unsigned p = (busy * 1000u + dt / 2) / dt;
        sprintf(out, "CPU proc %u.%u%% loop %u.%u%%", p / 10, p % 10, (1000 - p) / 10,
                (1000 - p) % 10);
    }
    strcat(out, "\nPID CPU% MS KiB");
    unsigned seen = 0;
    struct cpu_row rows[CPU_ROWS];
    for (struct proc *p = procs; p; p = p->next) {
        char row[56], percent[12] = "-", ms[12] = "-";
        if (platform == VITA_BOARD) {
            sprintf(ms, "%u", p->cpu_ms);
            for (unsigned i = 0; valid && i < sample->count; ++i) {
                if (sample->rows[i].pid != p->pid) continue;
                unsigned delta = p->cpu_ms - sample->rows[i].ms;
                if (delta <= dt) {
                    unsigned v = (delta * 1000u + dt / 2) / dt;
                    sprintf(percent, "%u.%u", v / 10, v % 10);
                }
                break;
            }
        }
        sprintf(row, "\n%d %s %s %u", p->pid, percent, ms, resident_pages(p) * (PAGE_SIZE / 1024));
        if (seen == CPU_ROWS || strlen(out) + strlen(row) + 5 >= MSG) {
            strcat(out, "\n...");
            break;
        }
        strcat(out, row);
        rows[seen++] = (struct cpu_row){p->pid, p->cpu_ms};
    }
    memcpy(sample->rows, rows, seen * sizeof *rows);
    sample->count = seen;
    sample->when = now;
    sample->total = process_ms;
    sample->valid = 1;
}

/* Cumulative clocks are paged without disturbing the legacy sample window. */
static void cpu_page(char *out, unsigned offset)
{
    if (platform != VITA_BOARD) {
        strcpy(out, "CPU unavailable (emu)");
        return;
    }
    unsigned now = cpu_now();
    charge_cpu(now);
    unsigned used = snprintf(out, MSG, "CPU ticks %u", now);
    unsigned n = 0;
    for (struct proc *p = procs; p; p = p->next, ++n) {
        if (n < offset) continue;
        char row[48];
        unsigned len = snprintf(row, sizeof row, "\n%d %u %u", p->pid, p->cpu_ms,
                                resident_pages(p) * (PAGE_SIZE / 1024));
        if (used + len + sizeof "\n[offset 4294967295]" > MSG) {
            snprintf(out + used, MSG - used, "\n[offset %u]", n);
            return;
        }
        memcpy(out + used, row, len + 1);
        used += len;
    }
}

/* The keypad's monitor reads the process list directly instead of parsing a
 * 208-byte command reply. A single sampling window covers every live PID. */
static void proc_list_page(char *out, unsigned cap, unsigned offset);
static unsigned top_when, top_total, top_sample_id;
static int top_cpu = -1;

void proc_top_sample(int reset)
{
    unsigned now = cpu_now();
    charge_cpu(now);
    unsigned dt = now - top_when, busy = process_ms - top_total;
    int valid = !reset && top_sample_id && platform == VITA_BOARD &&
                dt >= 100u && dt <= 10000u && busy <= dt;
    top_cpu = valid ? (int)((busy * 1000u + dt / 2) / dt) : -1;
    for (struct proc *p = procs; p; p = p->next) {
        unsigned delta = p->cpu_ms - p->top_ms;
        p->top_pct = valid && p->top_sample == top_sample_id && delta <= dt
                         ? (int)((delta * 1000u + dt / 2) / dt) : -1;
        p->top_ms = p->cpu_ms;
        p->top_sample = top_sample_id + 1;
    }
    ++top_sample_id;
    top_when = now;
    top_total = process_ms;
}

/* Walk the display ranking without mutating the scheduler's process list. */
static struct proc *top_next(const struct proc *previous)
{
    struct proc *best = NULL;
    for (struct proc *p = procs; p; p = p->next) {
        if (previous && (p->top_pct > previous->top_pct ||
            (p->top_pct == previous->top_pct && p->pid <= previous->pid))) continue;
        if (!best || p->top_pct > best->top_pct ||
            (p->top_pct == best->top_pct && p->pid < best->pid)) best = p;
    }
    return best;
}

__attribute__((noinline, used)) unsigned proc_top_page(unsigned *offset, char *out, unsigned rows, unsigned stride)
{
    unsigned sw[5];
    swap_stats(sw);
    unsigned ram_used, ram_total;
    const int has_ram = ram_usage_bytes(&ram_used, &ram_total);
    const unsigned header = 4 + !!sw[2] + !!sw[4], total = header + proc_count + 1 + TASK_COUNT;
    unsigned last = total > rows ? total - rows : 0;
    if (*offset > last) *offset = last;
    unsigned start = *offset;
    memset(out, 0, rows * stride);
    for (unsigned i = 0; i < rows && start + i < header; ++i) {
        char *line = out + i * stride;
        switch (start + i) {
        case 0: snprintf(line, stride, "top %u ms", uptime_ms); break;
        case 1:
            if (top_cpu >= 0) snprintf(line, stride, "CPU %u.%u%%", top_cpu / 10, top_cpu % 10);
            else snprintf(line, stride, "%s", platform == VITA_BOARD ? "CPU sampling" : "CPU unavailable (emu)");
            break;
        case 2:
            if (has_ram) {
                unsigned avail = (ram_total - ram_used) / 1024;
                unsigned total_kib = ram_total / 1024;
                snprintf(line, stride, "RAM %uT %uU %uA KiB", total_kib, total_kib - avail, avail);
            } else
                snprintf(line, stride, "RAM unavailable");
            break;
        default: {
            unsigned row = start + i - 3;
            if (sw[2] && row == 0)
                snprintf(line, stride, "VRAM %u/%u KiB", sw[1], sw[2]);
            else if (sw[4] && row == (unsigned)!!sw[2])
                snprintf(line, stride, "Swap SD %u/%u KiB", sw[3], sw[4]);
            else
                snprintf(line,stride,"%s",stride>=27?"  PID NAME       S CPU":" PID NAME    S CPU");
            break;
        }
        }
    }
    unsigned n = header;
    for (struct proc *p = top_next(NULL); p && n < start + rows; p = top_next(p), ++n) {
        if (n < start) continue;
        char *line = out + (n - start) * stride;
        char name[11], percent[6];
        unsigned name_width=stride>14?stride-14:0;
        if(name_width>10)name_width=10;
        memset(name,' ',name_width);name[name_width]=0;
        unsigned len=strlen(p->name);
        memcpy(name,p->name,len<name_width?len:name_width);
        char state = p->state == PROC_ZOMBIE ? 'Z' : p->state == PROC_STOPPED ? 'T' :
                     p->state == PROC_BLOCKED ? 'S' : 'R';
        if (p->top_pct >= 0) snprintf(percent, sizeof percent, "%3u%%", (unsigned)(p->top_pct + 5) / 10);
        else strcpy(percent, "   -");
        snprintf(line, stride, "%5d %s %c %s", p->pid, name, state, percent);
    }
    unsigned service = header + proc_count;
    for (unsigned j = 0; j <= TASK_COUNT; ++j) {
        unsigned k = service + j;
        if (k < start || k >= start + rows) continue;
        char *line = out + (k - start) * stride;
        if (!j) snprintf(line, stride, "SYSTEM TASKS");
        else {
            struct task *t = &tasks[j - 1];
            snprintf(line, stride, "%s  %s  %u", t->name, t->paused ? "stop" : "run", t->runs);
        }
    }
    return total;
}

volatile unsigned proc_ticks;
char proc_stdout[256];
unsigned proc_stdout_len;

enum { TTY_IN_CAP = 512, TTY_OUT_CAP = MSG };

struct ttybuf {
    struct pty *pty;
    char in[TTY_IN_CAP];
    unsigned in_head, in_tail, in_count;
    char out[TTY_OUT_CAP];
    unsigned out_len;
    char background[MSG];
    unsigned bg_len;
    char job[NET_TICKET + 1];
    char job_out[MSG];
    unsigned job_len;
    int job_pid, job_parent, job_live, job_status, foreground_pgid;
    int result, login_pending;
    unsigned session; /* Root shell PID/generation, zero means no private tab. */
    struct cpu_sample sample;
};

struct tab {
    struct tab *next;
    int tty;
    int owner, fd; /* 0: transport; >0: owner PID; -1: deferred hangup. */
    struct ttybuf buf;
};
static struct pty keypad;
static struct ttybuf builtin_ttys[TTY_FIRST_TAB];
static char local_aux[TTY_VT_COUNT][sizeof "/bin/" + BIN_NAME];
static struct tab *tabs;
static int reap_ptms;
static void collect_ptms(void);
static int ptm_ioctl(struct proc *, int, unsigned, uint32_t);

static struct tab *find_tab(int tty)
{
    for (struct tab *tab = tabs; tab && tab->tty <= tty; tab = tab->next)
        if (tab->tty == tty) return tab;
    return NULL;
}

static int ptm_owner_of(int tty, int session)
{
    struct tab *t = tty >= TTY_FIRST_TAB ? find_tab(tty) : NULL;
    return t && t->owner > 0 && t->buf.session == (unsigned)session ? t->owner : 0;
}

static struct tab *owned_master(const struct proc *owner, int fd)
{
    for (struct tab *tab = tabs; tab; tab = tab->next)
        if (tab->owner == owner->pid && tab->fd == fd) return tab;
    return NULL;
}

/* Additional consoles are allocated lazily and survive remote reset. */
struct local_vt { struct ttybuf buf; struct pty keypad; };
static struct local_vt *vts[TTY_VT_COUNT - 1];

__attribute__((noinline, used)) int tty_vt_prepare(unsigned slot)
{
    if (slot >= TTY_VT_COUNT) return -EINVAL_;
    if (!slot) return TTY_LOCAL;
    if (!vts[slot - 1]) {
        struct local_vt *v = kmalloc(MEM_TTY, sizeof *v);
        if (!v) return -ENOMEM_;
        memset(v, 0, sizeof *v);
        pty_init(&v->keypad, 0, (struct winsize){10,26,0,0});
        vts[slot - 1] = v;
    }
    return tty_vt_id(slot);
}

static struct pty *find_keypad(int tty)
{
    unsigned number = tty_vt_number(tty);
    if (number == 1) return &keypad;
    if (number && vts[number - 2]) return &vts[number - 2]->keypad;
    return NULL;
}

static struct ttybuf *find_tty(int tty)
{
    if (tty < 0) return NULL;
    if (tty < TTY_FIRST_TAB) return &builtin_ttys[tty];
    unsigned number = tty_vt_number(tty);
    if (number) return vts[number - 2] ? &vts[number - 2]->buf : NULL;
    struct tab *tab = find_tab(tty);
    return tab ? &tab->buf : NULL;
}

int tty_foreground_child(const struct proc *p,int target)
{
    if(!p||target<=0||p->background||p->pid==target)return 0;
    struct ttybuf *t=find_tty(p->tty);
    if(!t||!t->pty||t->pty->foreground!=p->pgid)return 0;
    for(unsigned i=0;p&&i<proc_count;i++,p=proc_by_pid(p->ppid))
        if(p->pid==target)return 1;
    return 0;
}

int tty_camera_visible(const struct proc *p)
{
    int target=0;
    int tty=console_camera_target(&target);
    if(tty<0||!tty_vt_number(tty)||tty_session_origin(p)!=tty)return 0;
    if(target==p->pid)return 1;
    if(p->background)return 0;
    struct ttybuf *t=find_tty(p->tty);
    if(!t)return 0;
    if(target){
        /* A foreground job in the focused Terminal's own PTY is local.
           Merely inheriting its VT or process group does not grant access. */
        /* A graphical child needs its own visible surface. Only a CLI
           capture may use the terminal's foreground authorization. */
        for(int i=0;i<MAX_FDS;i++)if(p->fds[i].type==FD_WFB)return 0;
        return tty_foreground_child(p,target);
    }
    if(p->tty!=tty)return 0;
    struct pty *kp=find_keypad(tty);
    return (kp&&kp->foreground==p->pgid)||(t->job_live&&t->foreground_pgid==p->pgid);
}

static struct cpu_sample *tty_sample(int tty)
{
    static struct cpu_sample detached;
    struct ttybuf *t = find_tty(tty);
    return t ? &t->sample : &detached;
}

static struct proc *proc_alloc(void)
{
    if (next_pid == INT_MAX) return NULL;
    struct proc *p = kmalloc(MEM_PROCESS, sizeof *p);
    if (!p) return NULL;
    memset(p, 0, sizeof *p);
    p->top_pct = -1;
    return p;
}

static void proc_insert(struct proc *p)
{
    if (proc_tail) proc_tail->next = p;
    else procs = p;
    proc_tail = p;
    ++proc_count;
}

static void proc_reap(struct proc *p)
{
    struct proc *prev = NULL;
    struct proc **link = &procs;
    while (*link && *link != p) {
        prev = *link;
        link = &prev->next;
    }
    if (!*link) return;
    *link = p->next;
    if (proc_tail == p) proc_tail = prev;
    --proc_count;
    page_free(p->kstack);
    free(p);
}

static void free_user_pages(struct proc *p);

__attribute__((used)) void (*const proc_abi[])(void) = {
    (void (*)(void))proc_init,        (void (*)(void))proc_create_user,
    (void (*)(void))proc_run,         (void (*)(void))proc_wait,
    (void (*)(void))proc_kill,        (void (*)(void))page_free_count,
    (void (*)(void))proc_create_elf_mem, (void (*)(void))proc_spawn_path,
    (void (*)(void))proc_list_text,   (void (*)(void))shell_service,
    (void (*)(void))proc_wake_blocked, (void (*)(void))tty_console_input,
    (void (*)(void))proc_by_pid,
};

void proc_init(void)
{
    volatile uintptr_t keep = 0;
    for (unsigned i = 0; i < sizeof proc_abi / sizeof *proc_abi; ++i)
        keep ^= (uintptr_t)proc_abi[i];
    (void)keep;
    current = NULL;
    while (procs) {
        fd_close_all(procs);
        free_user_pages(procs);
        proc_reap(procs);
    }
    while (tabs) {
        struct tab *next = tabs->next;
        free(tabs->buf.pty);
        free(tabs);
        tabs = next;
    }
    reap_ptms = 0;
#ifdef PIOS_PAN
    service_user_reset();
#endif
    for (unsigned i = 0; i < TTY_VT_COUNT - 1; i++) {
        free(vts[i]);
        vts[i] = NULL;
    }
    memset(builtin_ttys, 0, sizeof builtin_ttys);
    memset(local_aux, 0, sizeof local_aux);
    pty_init(&keypad, 0, (struct winsize){10,26,0,0});
    next_pid = 1;
    net_drop(0);
    dispatch_after = 0;
    dispatch_tty = -1;
    process_ms = 0;
    proc_ticks = 0;
    proc_stdout_len = 0;
    proc_stdout[0] = 0;
    arch_trap_init();
    mmu_init();
    arch_timer_init();
}

int proc_pid_at(unsigned index)
{
    struct proc *p = procs;
    while (p && index) { p = p->next; --index; }
    return p ? p->pid : 0;
}

struct proc *proc_by_pid(int pid)
{
    if (pid <= 0)
        return NULL;
    for (struct proc *p = procs; p; p = p->next)
        if (p->pid == pid) return p;
    return NULL;
}

/* Allocator pages are 4 KiB aligned. Tag evicted entries without growing
 * every process descriptor. Only inactive userspace frames are reclaimable. */
enum { SWAP_RESERVE_PAGES = 8 };
struct backing_page { unsigned offset; uint8_t digest[16]; };
struct exec_backing {
    unsigned refs, count, capacity;
    struct bin_image *bin;
    FIL *file;
    unsigned drive;
    struct backing_page pages[];
};

static void exec_backing_drop(struct exec_backing *b)
{
    if (!b || --b->refs) return;
    if (b->bin) bin_release(b->bin);
    if (b->file) {
        (void)f_close(b->file);
        free(b->file);
    }
    free(b);
}

int proc_exec_volume_busy(unsigned drive)
{
    for (struct proc *p=procs; p; p=p->next)
        if (p->exec_file && p->exec_file->drive==drive) return 1;
    return 0;
}

static int exec_read_page(const struct exec_backing *b, unsigned slot, void *dst)
{
    if (!b || !slot || slot>b->count) return -EFAULT_;
    const struct backing_page *page=&b->pages[slot-1];
    /* Signed PKGs retain their authenticated generation; bin_read verifies
     * all touched blocks. Raw FAT ELFs pin a read-only open file (FatFs
     * denies write/unlink while pinned), with per-page load-time digests
     * in kernel RAM to reject even out-of-band SD modification. */
    if (b->bin) return bin_read(b->bin,page->offset,dst,PAGE_SIZE);
    UINT n=0;
    FRESULT fr=f_lseek(b->file,page->offset);
    if (!fr) fr=f_read(b->file,dst,PAGE_SIZE,&n);
    if (fr || n!=PAGE_SIZE) return -EIO_;
    uint8_t digest[16];
    crypto_blake2b(digest,sizeof digest,dst,PAGE_SIZE);
    return crypto_verify16(digest,page->digest) ? -EIO_ : 0;
}


/* Grow only for mapped pages, bounded by the architecture's VA span and
 * actual kernel heap availability, rather than a per-process quota.
 * Retain the old vector on allocation failure. */
static int user_pages_reserve(struct user_page **pages, unsigned *capacity, unsigned need)
{
    const unsigned limit = USER_SPAN / PAGE_SIZE;
    if (need > limit) return 0;
    if (need <= *capacity) return 1;
    unsigned n = *capacity ? *capacity : 8;
    while (n < need) n *= 2;
    if (n > limit) n = limit;
    if (!heap_can_alloc(n * sizeof(struct user_page))) return 0;
    struct user_page *next = krealloc(MEM_PROCESS, *pages, n * sizeof *next);
    if (!next) return 0;
    *pages = next;
    *capacity = n;
    return 1;
}

static unsigned resident_pages(const struct proc *p)
{
    unsigned n = 0;
    for (unsigned i = 0; i < p->n_pages; ++i)
        n += p->user_pages[i].pa && !(p->user_pages[i].pa & SWAPPED);
    return n;
}

/* Drop reconstructible read-only frames, not dirty pages. Round-robin
 * over resident pages so a large sequential scan cannot repeatedly eject
 * the page it just filled. Never evict pages of a process whose address
 * space is in use by syscall copying. Only the user fault/anonymous
 * allocation paths explicitly permit local clean eviction. */
static int evict_clean_one(const struct proc *exclude, int self)
{
    for (unsigned pass=0; pass<3; ++pass) {
        for (struct proc *p=procs;p;p=p->next) {
            if (!p->exec_file || !p->n_pages) continue;
            if (pass<2 ? p==current || p==exclude ||
                  p->state!=(pass==0?PROC_BLOCKED:PROC_READY)
                : !self || p!=current || p->state!=PROC_RUNNING) continue;
            uint32_t pc=current ? current->tf->pc & ~(uint32_t)(PAGE_SIZE-1) : 0;
            /* An allocating app must not consume its last few reconstructible
             * frames: a fault may require its instruction page and data on
             * both sides of a page boundary. Preserve this tiny working set
             * of three clean frames when anonymous allocations self-reclaim. */
            if (pass==2 && self==2) {
                unsigned resident=0;
                for (unsigned i=0;i<p->n_pages;++i)
                    resident += p->user_pages[i].file_ref && p->user_pages[i].pa;
                if (resident<=3) continue;
            }
            unsigned i=p->clean_cursor;
            if (i>=p->n_pages) i=0;
            for (unsigned j=0;j<p->n_pages;++j) {
                struct user_page *u=&p->user_pages[i];
                if (u->refault || !u->file_ref || u->prot || !u->pa || (u->pa & SWAPPED) ||
                    u->va==p->clean_pin || (p==current && u->va==pc)) {
                    if (++i==p->n_pages) i=0;
                    continue;
                }
                mmu_unmap_user(p->l2_table,u->va);
                page_free(u->pa);
                u->refault=1;
                u->pa=0;
                p->clean_cursor=i+1==p->n_pages?0:i+1;
                return 1;
            }
        }
    }
    return 0;
}

static int evict_swap_one(const struct proc *exclude)
{
    if (!swap_is_enabled())
        return 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (struct proc *p = procs; p; p = p->next) {
            if (p == current || p == exclude ||
                p->state != (pass == 0 ? PROC_BLOCKED : PROC_READY))
                continue;
            for (unsigned i = p->n_pages; i > 0; --i) {
                uintptr_t pa = p->user_pages[i - 1].pa;
                if (!pa || (pa & SWAPPED) || p->user_pages[i - 1].file_ref ||
                    p->user_pages[i - 1].refault)
                    continue;
                /* The physical alias must see any dirty userspace lines. */
                arch_mmu_flush();
                unsigned h = swap_store((const void *)pa);
                if (!h)
                    continue;
                mmu_unmap_user(p->l2_table, p->user_pages[i - 1].va);
                p->user_pages[i - 1].pa = ((uintptr_t)h << 1) | SWAPPED;
                page_free(pa);
                return 1;
            }
        }
    }
    return 0;
}

/* ARM926 has no hardware accessed bit. A refault is evidence that
 * reclaim discarded part of a working set. Prefer cold pages of either
 * kind until a full scan fails, then give every resident page another
 * turn. Never age nonresident executable pages before their refault. */
static int evict_one(const struct proc *exclude, int self)
{
    if (evict_clean_one(exclude,self) || evict_swap_one(exclude)) return 1;
    int aged=0;
    for (struct proc *p=procs;p;p=p->next) {
        if (p==current ? !self : (p==exclude ||
            (p->state!=PROC_READY && p->state!=PROC_BLOCKED))) continue;
        for (unsigned i=0;i<p->n_pages;++i) {
            struct user_page *u=&p->user_pages[i];
            if (u->refault && u->pa && !(u->pa & SWAPPED)) {
                u->refault=0;
                aged=1;
            }
        }
    }
    return aged && (evict_clean_one(exclude,self) || evict_swap_one(exclude));
}

enum reserve_policy { MAY_SPEND_RESERVE, KEEP_RESERVE };

static uintptr_t proc_take_frame(const struct proc *exclude, enum reserve_policy policy, enum mem_owner owner)
{
    /* An anonymous allocation may replace an inactive frame one-for-one,
     * but must not consume an emergency frame when nothing can be evicted.
     * ELF/stack allocations retain their preexisting reserve policy. */
    if (page_free_count() <= SWAP_RESERVE_PAGES &&
        !evict_one(exclude,policy==KEEP_RESERVE ? 2 : 0) &&
        policy == KEEP_RESERVE)
        return 0;
    return page_alloc_for(owner);
}

static uintptr_t proc_alloc_page(const struct proc *exclude, enum mem_owner owner)
{
    return proc_take_frame(exclude, MAY_SPEND_RESERVE, owner);
}

static int page_in_internal(struct proc *p, unsigned i, int reclaim, int self)
{
    uintptr_t tag = p->user_pages[i].pa;
    unsigned ref=p->user_pages[i].file_ref;
    if (tag && !(tag & SWAPPED)) return 0;
    if (!tag && !ref) return -EFAULT_;
    if (ref && (tag || p->user_pages[i].prot)) return -EFAULT_;
    /* Keep reserve if possible. A syscall copying a range may not discard
     * its earlier loaded pages. Direct user fault can discard its own
     * cold RO pages (except instruction page). */
    if (ref && page_free_count()<=SWAP_RESERVE_PAGES &&
        (!reclaim || !evict_one(p,self)) &&
        (!page_free_count() || self)) return -ENOMEM_;
    uintptr_t pa = page_alloc_for(MEM_USER);
    if (!pa && reclaim && evict_one(p,self))
        pa=page_alloc_for(MEM_USER);
    if (!pa) return -ENOMEM_;
    unsigned h=(unsigned)(tag >> 1);
    int rc=ref ? exec_read_page(p->exec_file,ref,(void *)pa) : swap_load(h,(void *)pa);
    if (rc < 0 || mmu_map_user(p->l2_table, p->user_pages[i].va, pa, p->user_pages[i].prot) < 0) {
        page_free(pa);
        return rc < 0 ? rc : -EFAULT_;
    }
    p->user_pages[i].pa = pa;
    if (!ref) {
        p->user_pages[i].refault=1;
        swap_drop(h);
    }
    arch_mmu_flush();
    return 0;
}
static int page_in(struct proc *p,unsigned i,int reclaim)
{ return page_in_internal(p,i,reclaim,0); }

static int proc_swapoff(void)
{
    unsigned n = 0;
    for (struct proc *p = procs; p; p = p->next)
        for (unsigned i = 0; i < p->n_pages; ++i)
            n += (p->user_pages[i].pa & SWAPPED) != 0;
    if (n > page_free_count())
        return -ENOMEM_;
    for (struct proc *p = procs; p; p = p->next) {
        for (unsigned i = 0; i < p->n_pages; ++i) {
            int rc = p->user_pages[i].pa & SWAPPED ? page_in(p, i, 0) : 0;
            if (rc < 0)
                return rc;
        }
    }
    return swap_disable();
}

static int user_range_ok(struct proc *p, uint32_t va, uint32_t len, int write)
{
    if (!p)
        return 0;
    if (!len)
        return va >= USER_BASE && va < USER_BASE + USER_SPAN;
    if (va < USER_BASE || len > USER_SPAN || va > USER_BASE + USER_SPAN - len)
        return 0;
    uint32_t start = va & ~(uint32_t)(PAGE_SIZE - 1u);
    uint32_t end = (va + len - 1u) & ~(uint32_t)(PAGE_SIZE - 1u);
    for (uint32_t page = start; page <= end; page += PAGE_SIZE) {
        int found = 0;
        for (unsigned i = 0; i < p->n_pages; ++i) {
            if (p->user_pages[i].va == page) {
                if ((write && !p->user_pages[i].prot) || page_in(p, i, 1) < 0)
                    return 0;
                found = 1;
                break;
            }
        }
        if (!found)
            return 0;
    }
    return 1;
}

static int copy_from_user(struct proc *p, uint32_t va, void *dst, uint32_t len)
{
    if (!len)
        return 0;
    if (!user_range_ok(p, va, len, 0))
        return -EFAULT_;
    memcpy(dst, (const void *)(uintptr_t)va, len);
    return 0;
}

static int copy_to_user(struct proc *p, uint32_t va, const void *src, uint32_t len)
{
    if (!len)
        return 0;
    if (!user_range_ok(p, va, len, 1))
        return -EFAULT_;
    memcpy((void *)(uintptr_t)va, src, len);
    return 0;
}

static int copy_string_from_user(struct proc *p, uint32_t va, char *dst, unsigned cap)
{
    if (!p || !va || !cap)
        return -EFAULT_;
    for (unsigned i = 0; i < cap; ++i) {
        if (!user_range_ok(p, va + i, 1, 0))
            return -EFAULT_;
        char c = *(const volatile char *)(uintptr_t)(va + i);
        dst[i] = c;
        if (!c)
            return 0;
    }
    dst[cap - 1] = 0;
    return -ENAMETOOLONG_;
}

static void free_user_pages(struct proc *p)
{
    for (unsigned i = 0; i < p->n_pages; ++i) {
        uintptr_t pa = p->user_pages[i].pa;
        if (pa & SWAPPED) swap_drop((unsigned)(pa >> 1));
        else page_free(pa);
    }
    free(p->user_pages);
    p->user_pages = NULL;
    p->n_pages = p->page_capacity = 0;
    p->anon_next = p->clean_cursor = p->clean_pin = 0;
    exec_backing_drop(p->exec_file); p->exec_file=NULL;
    mmu_l2_free(p->l2_table);
    p->l2_table = 0;
}

static struct proc *terminate_one(struct proc *p, int status)
{
    if (!p || p->state == PROC_ZOMBIE || p->state == PROC_UNUSED)
        return NULL;
    struct ttybuf *screen_tty = find_tty(p->tty);
    if (screen_tty && screen_tty->pty) pty_leave_alt(screen_tty->pty, p->pid);
    if (current == p)
        mmu_switch_user(0);
    if (status >= 128) {
        char detail[48];
        snprintf(detail, sizeof detail, "pid=%d tty=%d status=%d", p->pid, p->tty, status);
        klog("proc", "exit", detail);
    }
    net_drop(p->pid);
#ifdef PIOS_PAN
    pan_socket_drop(p->pid);
#endif
    fd_close_all(p);
    free_user_pages(p);
    p->exit_status = status;
    p->state = PROC_ZOMBIE;
    wm_child_exit(p->ppid);
    p->blocked = 0;
    p->waiting_ticket[0] = 0;
    struct proc *child = NULL;
    struct ttybuf *t = find_tty(p->tty);
    if (t) {
        if (t->session == (unsigned)p->pid) t->result = status & 255;
        if (t->job_live && t->job_pid == p->pid)
            t->job_status = status;
        child = proc_by_pid(p->waiting_pid);
        if (child && child->ppid != p->pid) child = NULL;
    }
    if (p->ppid > 0) {
        struct proc *parent = proc_by_pid(p->ppid);
        if (parent && parent->state != PROC_UNUSED && parent->state != PROC_ZOMBIE) {
            parent->sig_pending |= 1u << SIGCHLD;
            if (parent->state == PROC_BLOCKED)
                parent->state = PROC_READY;
        }
    }
    return child;
}

static void proc_terminate(struct proc *p, int status)
{
#ifdef PIOS_PAN
    /* If the user-space supervisor dies, no orphan service is allowed to
     * outlive its owner. Clean the process tree, not arbitrary named apps. */
    if(p && p->pid==service_user_owner()) {
        service_user_release(p->pid);
        for(struct proc *q=procs;q;q=q->next) {
            if(q==p||q->state==PROC_ZOMBIE)continue;
            struct proc *a=q;
            for(unsigned depth=0;a&&a->ppid&&depth<proc_count;depth++) {
                if(a->ppid==p->pid){proc_kill(q->pid,SIGKILL);break;}
                a=proc_by_pid(a->ppid);
            }
        }
    }
#endif
    /* A nested foreground is not detached. Walk iteratively now that the
     * number of processes is bounded by memory rather than a tiny table. */
    if (p && p->tty >= 0 && (p->is_shell || ptm_owner_of(p->tty, p->pid))) {
        /* A recycled tab must never inherit the old session's processes. */
        struct ttybuf *tty = find_tty(p->tty);
        if (tty && tty->job_live) tty->job_status = 128 + SIGHUP;
        p->waiting_pid = 0;
        for (struct proc *q = procs; q; q = q->next) {
            if (p == q || q->tty != p->tty) continue;
            if (tty && tty->pty) pty_leave_alt(tty->pty, q->pid);
            q->tty = -2;
            if (q->ppid == p->pid) q->ppid = 0;
            for (unsigned i = 0; i < MAX_FDS; i++)
                if (q->fds[i].type == FD_CONSOLE) q->fds[i].type = FD_NULL;
            if (!q->disowned && q->state != PROC_ZOMBIE) {
                if (!q->sig_handler[SIGHUP]) { q->term_sig = SIGHUP; terminate_one(q, 128 + SIGHUP); }
                else {
                    proc_kill(q->pid, SIGHUP);
                    if (q->state == PROC_STOPPED) proc_kill(q->pid, SIGCONT);
                }
            }
        }
    }
    struct proc *child = terminate_one(p, status);
    while (child) {
        child->term_sig = SIGINT;
        struct proc *next = terminate_one(child, 128 + SIGINT);
        proc_reap(child);
        child = next;
    }
    proc_wake_blocked();
}

unsigned oom_kills;

/* Only called at the top-level user allocation/fault boundary. No FS lock,
 * live copy_from_user range or partially constructed process may be held.
 * Complete normal SIGKILL teardown before retrying the allocation once. */
static __attribute__((noinline)) int oom_kill(unsigned needed)
{
    struct proc *victim = NULL;
    unsigned best = 0;
    for (struct proc *p = procs; p; p = p->next) {
        unsigned score = oom_releasable(p, current);
        if (score < needed || score <= best || ptm_owner_of(p->tty, p->pid)) continue;
#ifdef PIOS_PAN
        if (p->pid == service_user_owner()) continue;
#endif
        victim = p;
        best = score;
    }
    if (!victim) return 0;
    char detail[64];
    snprintf(detail, sizeof detail, "pid=%d req=%d pages=%u", victim->pid, current->pid, best);
    klog("oom", "kill", detail);
    ++oom_kills;
    victim->term_sig = SIGKILL;
    proc_terminate(victim, 128 + SIGKILL);
    return 1;
}

/* A translation fault resumes at the faulting instruction, never via
 * the blocked syscall restart path. Ignore unrelated TTY/pipe wakes. */
static int waiting_swap(const struct proc *p)
{
    if (p->state!=PROC_BLOCKED || !p->tf) return 0;
    if (p->blocked) return p->tf->r[7]==SYS_ALLOC_PAGE;
    return p->tf->kind==TRAP_DABT || p->tf->kind==TRAP_PABT;
}

void proc_wake_blocked(void)
{
    for (struct proc *p = procs; p; p = p->next)
        if (p->state == PROC_BLOCKED && !waiting_swap(p)) p->state = PROC_READY;
}

void proc_storage_wake(void)
{
    for (struct proc *p = procs; p; p = p->next)
        if (p->state == PROC_BLOCKED && p->blocked &&
            (p->tf->r[7] == SYS_DISKS ||
             (p->tf->r[7] == SYS_IOCTL && p->tf->r[1] == TIOCWAITSTORAGE)))
            p->state = PROC_READY;
}

static int waiting_input(struct proc *p)
{
    unsigned fd = p->tf->r[0];
    return p->blocked && p->tf->r[7] == SYS_READ && fd < MAX_FDS &&
           (p->fds[fd].type == FD_INPUT || p->fds[fd].type == FD_WINPUT);
}

static int waiting_fb(const struct proc *p)
{
    unsigned fd = p->tf->r[0];
    return p->blocked && p->tf->r[7] == SYS_IOCTL &&
           p->tf->r[1] == FBIO_WAIT_WRITABLE && fd < MAX_FDS &&
           (p->fds[fd].type == FD_FB || p->fds[fd].type == FD_WFB);
}

static int waiting_ptm(const struct proc *p)
{
    unsigned fd = p->tf->r[0];
    return p->blocked && p->tf->r[7] == SYS_IOCTL && p->tf->r[1] == PTM_WAIT &&
           fd < MAX_FDS && p->fds[fd].type == FD_PTM;
}

void proc_wm_wake(int pid)
{
    struct proc *p=pid?proc_by_pid(pid):NULL;
    if(p && p->state==PROC_BLOCKED && p->blocked && p->tf->r[7]==SYS_IOCTL &&
       p->tf->r[1]==WMIO_WAIT) p->state=PROC_READY;
}

void proc_wm_revoke(void)
{
    for(struct proc *p=procs;p;p=p->next) for(unsigned i=0;i<MAX_FDS;i++) {
        unsigned type=p->fds[i].type;
        if(type==FD_WM || type==FD_WFB || type==FD_WINPUT)p->fds[i].type=FD_WLOST;
    }
}

static int process_input_pending(int pid)
{
    return pid==input_owner ? input_keys_pending() : wm_input_pending(pid);
}

void proc_fb_wake(int pid)
{
    if (!pid) return;
    struct proc *p = proc_by_pid(pid);
    if (p && p->state == PROC_BLOCKED && waiting_fb(p)) p->state = PROC_READY;
}

void proc_input_wake(int pid)
{
    struct proc *p = proc_by_pid(pid);
    if (!p || p->state != PROC_BLOCKED) return;
    if (waiting_input(p) || (waiting_ptm(p) && process_input_pending(pid)) ||
                           (waiting_fb(p) && (p->tf->r[2] & FB_WAIT_INPUT) &&
                            process_input_pending(pid)))
        p->state = PROC_READY;
}

void proc_net_wake(int pid)
{
    struct proc *p = proc_by_pid(pid);
    if (p && p->waiting_ticket[0] && p->state == PROC_BLOCKED)
        p->state = PROC_READY;
}

/* ---------------- ELF32 ARM loader ---------------- */

struct elf_hdr {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version, entry, phoff, shoff, flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct elf_phdr {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};

enum { PT_LOAD_ = 1, PF_W_ = 2 };

struct elf_reader {
    const uint8_t *mem;
    unsigned mem_len;
    FIL *file;
    unsigned file_len;
    struct bin_image *bin;
    int retain_file;
};

struct elf_image {
    uintptr_t l2;
    struct user_page *pages;
    unsigned n_pages, capacity;
    uint32_t entry;
    struct exec_backing *back;
};

static struct elf_image load_tmp;
static struct elf_phdr load_phdrs[16];


/* SVC handling and the ELF loader are serialized. Copy caller data before
 * changing its address space; the new image receives its own copy. */
struct startup_vector {
    char *text;
    unsigned count, used, capacity;
};
static struct startup_args {
    struct startup_vector argv, env;
} startup;

static void reset_startup(void)
{
    free(startup.argv.text);
    free(startup.env.text);
    memset(&startup, 0, sizeof startup);
}

/* Architecture bounds, not a fixed argument quota. The copied text and
 * the eventual argv/envp vectors must fit the same user VA span; the
 * physical allocator may fail before this bound and leave the old image intact. */
static int startup_size(unsigned extra_text, unsigned extra_count, unsigned *size)
{
    uint64_t bytes = (uint64_t)startup.argv.used + startup.env.used + extra_text +
        ((uint64_t)startup.argv.count + startup.env.count + extra_count + 2) * 4u + 7u;
    if (bytes > USER_SPAN) return -E2BIG_;
    if (size) *size = (unsigned)bytes;
    return 0;
}

static int startup_reserve(struct startup_vector *v, unsigned extra)
{
    int rc = startup_size(extra, 0, NULL);
    if (rc) return rc;
    unsigned need = v->used + extra;
    if (need <= v->capacity) return 0;
    unsigned capacity = v->capacity ? v->capacity : 64;
    while (capacity < need) {
        if (capacity > USER_SPAN / 2) { capacity = need; break; }
        capacity *= 2;
    }
    /* Don't reject a small final allocation merely because geometric growth
     * is too expensive at the end of the available physical memory. */
    if (!heap_can_alloc(capacity)) capacity = need;
    if (!heap_can_alloc(capacity)) return -ENOMEM_;
    char *text = krealloc(MEM_PROCESS, v->text, capacity);
    if (!text) return -ENOMEM_;
    v->text = text;
    v->capacity = capacity;
    return 0;
}

static int startup_append(struct startup_vector *v, const char *str)
{
    unsigned n = strlen(str) + 1;
    int rc = startup_size(n, 1, NULL);
    if (rc) return rc;
    rc = startup_reserve(v, n);
    if (rc) return rc;
    memcpy(v->text + v->used, str, n);
    v->used += n;
    ++v->count;
    return 0;
}

static int startup_account_pair(const char *key,const char *value)
{
    /* Only called with keys and numeric-account values from account.h. */
    char pair[80];
    int n=snprintf(pair,sizeof pair,"%s=%s",key,value);
    return n<0 || (unsigned)n>=sizeof pair ? -E2BIG_ : startup_append(&startup.env,pair);
}

static int startup_append_user(struct startup_vector *v, uint32_t va)
{
    if (!va) return -EFAULT_;
    int rc = startup_size(0, 1, NULL);
    if (rc) return rc;
    ++v->count; /* Include the new vector slot in every subsequent bound check. */
    for (;;) {
        if (va < USER_BASE || va >= USER_BASE + USER_SPAN || !user_range_ok(current, va, 1, 0))
            return -EFAULT_;
        unsigned room = PAGE_SIZE - (va & (PAGE_SIZE-1));
        const char *src = (const char *)(uintptr_t)va;
        const char *nul = memchr(src, 0, room);
        unsigned n = nul ? (unsigned)(nul - src) + 1 : room;
        rc = startup_reserve(v, n);
        if (rc) return rc;
        memcpy(v->text + v->used, src, n);
        v->used += n;
        if (nul) return 0;
        va += room;
    }
}

static int prepare_args(const char *name, uint32_t argc, uint32_t va)
{
    reset_startup();
    if (!argc && !va) return startup_append(&startup.argv, name);
    if (!argc || !va || (va & 3u)) return -EINVAL_;
    if (argc >= USER_SPAN / 4u) return -E2BIG_;
    if (va < USER_BASE || va > USER_BASE + USER_SPAN - (argc+1) * 4u) return -EFAULT_;
    uint32_t terminator;
    int rc = copy_from_user(current, va + argc*4u, &terminator, sizeof terminator);
    if (rc) return rc;
    if (terminator) return -EINVAL_;
    for (unsigned i = 0; i < argc; ++i) {
        uint32_t ptr;
        rc = copy_from_user(current, va+i*4u, &ptr, sizeof ptr);
        if (!rc) rc = startup_append_user(&startup.argv, ptr);
        if (rc) return rc;
    }
    return 0;
}

static int prepare_env(uint32_t va)
{
    if (!va) return 0;
    if (va & 3u) return -EINVAL_;
    for (;;) {
        uint32_t ptr;
        int rc = copy_from_user(current, va, &ptr, sizeof ptr);
        if (rc || !ptr) return rc;
        rc = startup_append_user(&startup.env, ptr);
        if (rc) return rc;
        va += 4;
    }
}

static int startup_stack_pages(unsigned baseline, const struct startup_args *args)
{
    if (!baseline || baseline > USER_SPAN / PAGE_SIZE) return -EINVAL_;
    if (!args) return (int)baseline;
    unsigned size;
    int rc = startup_size(0, 0, &size);
    if (rc) return rc;
    unsigned extra = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    /* Preserve the original runtime reserve (one of the two usual stack
     * pages was for startup data) while adding just enough startup pages. */
    if (extra > USER_SPAN / PAGE_SIZE - (baseline - 1)) return -E2BIG_;
    return (int)(baseline - 1 + extra);
}

static int elf_read(struct elf_reader *src, unsigned off, void *dst, unsigned len)
{
    if (src->bin)
        return bin_read(src->bin, off, dst, len);
    if (src->mem) {
        if (off > src->mem_len || len > src->mem_len - off)
            return -EINVAL_;
        memcpy(dst, src->mem + off, len);
        return 0;
    }
    if (off > src->file_len || len > src->file_len - off)
        return -EINVAL_;
    FRESULT rc = f_lseek(src->file, off);
    if (rc)
        return -EIO_;
    UINT n = 0;
    rc = f_read(src->file, dst, len, &n);
    if (rc || n != len)
        return -EIO_;
    return 0;
}

static int image_page(struct elf_image *img, uint32_t va, int writeable, int is_stack, unsigned ref)
{
    uint32_t page_va = va & ~(uint32_t)(PAGE_SIZE - 1u);
    for (unsigned i = 0; i < img->n_pages; ++i) {
        if (img->pages[i].va == page_va) {
            if (is_stack || ref || img->pages[i].file_ref)
                return -EINVAL_;
            if (writeable && !img->pages[i].prot) {
                if (mmu_map_user(img->l2, page_va, img->pages[i].pa, 1) < 0)
                    return -ENOMEM_;
                img->pages[i].prot = 1;
            }
            return 0;
        }
    }
    if (!user_pages_reserve(&img->pages, &img->capacity, img->n_pages + 1))
        return -ENOMEM_;
    uintptr_t pa = ref ? 0 : proc_alloc_page(NULL, MEM_USER);
    if (!ref && !pa)
        return -ENOMEM_;
    if (!ref && mmu_map_user(img->l2, page_va, pa, writeable) < 0) {
        page_free(pa);
        return -EINVAL_;
    }
    img->pages[img->n_pages].pa = pa;
    img->pages[img->n_pages].va = page_va;
    img->pages[img->n_pages].prot = writeable ? 1 : 0;
    img->pages[img->n_pages].refault=0;
    img->pages[img->n_pages].file_ref = ref;
    img->n_pages++;
    return 0;
}

static int image_find(struct elf_image *img, uint32_t va)
{
    uint32_t page_va = va & ~(uint32_t)(PAGE_SIZE - 1u);
    for (unsigned i = 0; i < img->n_pages; ++i)
        if (img->pages[i].va == page_va)
            return (int)i;
    return -1;
}

static void image_free(struct elf_image *img)
{
    for (unsigned i = 0; i < img->n_pages; ++i)
        page_free(img->pages[i].pa);
    free(img->pages);
    mmu_l2_free(img->l2);
    exec_backing_drop(img->back);
    memset(img, 0, sizeof *img);
}

/* Only disjoint, page-complete file bytes of read-only PT_LOAD segments.
 * Boundary, overlapping, BSS and writable pages retain the eager loader.
 * It is not safe to reconstruct a partly overwritten page from one header. */
static int file_page(unsigned header, unsigned nheaders, uint32_t va)
{
    const struct elf_phdr *h=&load_phdrs[header];
    if (h->flags & PF_W_ || va<h->vaddr || (va-h->vaddr)>h->filesz ||
        h->filesz-(va-h->vaddr)<PAGE_SIZE) return 0;
    for (unsigned i=0;i<nheaders;++i) {
        const struct elf_phdr *other=&load_phdrs[i];
        if (i==header || other->type!=PT_LOAD_ || !other->memsz) continue;
        if (va<other->vaddr+other->memsz && other->vaddr<va+PAGE_SIZE) return 0;
    }
    return 1;
}


static int elf_load(struct elf_reader *src, unsigned stack_pages, struct elf_image *img)
{
    struct elf_hdr eh;
    memset(img, 0, sizeof *img);
    if (stack_pages < 1 || stack_pages > USER_SPAN / PAGE_SIZE)
        return -EINVAL_;
    int rc = elf_read(src, 0, &eh, sizeof eh);
    if (rc)
        return rc;
    if (eh.ident[0] != 0x7f || eh.ident[1] != 'E' || eh.ident[2] != 'L' || eh.ident[3] != 'F' ||
        eh.ident[4] != 1 || eh.ident[5] != 1 || eh.type != 2 || eh.machine != 40 ||
        eh.version != 1 || eh.ehsize != sizeof eh || eh.phentsize != sizeof(struct elf_phdr) ||
        !eh.phnum || eh.phnum > 16)
        return -EINVAL_;
    rc = elf_read(src, eh.phoff, load_phdrs, (unsigned)eh.phnum * sizeof(struct elf_phdr));
    if (rc)
        return rc;
    img->l2 = proc_alloc_page(NULL, MEM_TABLE);
    if (!img->l2)
        return -ENOMEM_;
    int executable_entry=0;
    void *scratch=NULL;
    unsigned cold=0;
    int lazy=(src->bin && src->bin->disk_path[0]=='1') ||
             (src->file && src->file->obj.fs && src->file->obj.fs->pdrv==SD);
    for (unsigned i = 0; i < eh.phnum; ++i) {
        struct elf_phdr *ph = &load_phdrs[i];
        if (ph->type == 2 || ph->type == 3) goto invalid; /* no dynamic linker */
        if (ph->type != PT_LOAD_ || !ph->memsz)
            continue;
        if (ph->filesz > ph->memsz || ph->memsz > USER_SPAN || ph->vaddr < USER_BASE ||
            ph->vaddr > USER_BASE + USER_SPAN - ph->memsz)
            goto invalid;
        uint32_t entry = eh.entry & ~1u;
        if ((ph->flags & 1u) && entry >= ph->vaddr && entry - ph->vaddr < ph->filesz) executable_entry = 1;
        unsigned limit = src->mem ? src->mem_len : src->file_len;
        if (ph->filesz && (ph->offset > limit || ph->filesz > limit - ph->offset))
            goto invalid;
    }
    /* Headers are validated before checking overlap. Backing metadata is
     * bounded by actual file-backed pages, not a special application cap. */
    if (lazy) for (unsigned i=0;i<eh.phnum;++i) {
        struct elf_phdr *h=&load_phdrs[i];
        if (h->type!=PT_LOAD_ || !h->memsz) continue;
        for (uint32_t va=h->vaddr & ~(uint32_t)(PAGE_SIZE-1);
             va<h->vaddr+h->memsz;va+=PAGE_SIZE)
            cold += file_page(i,eh.phnum,va);
    }
    if (cold) {
        unsigned bytes=sizeof(struct exec_backing)+cold*sizeof(struct backing_page);
        if (!heap_can_alloc(bytes)) {rc=-ENOMEM_;goto fail;}
        img->back=kmalloc(MEM_PROCESS, bytes);
        if (!img->back) {rc=-ENOMEM_;goto fail;}
        memset(img->back,0,bytes);
        img->back->refs=1; img->back->capacity=cold; img->back->drive=SD;
        img->back->bin=src->bin;
        if (src->bin) bin_hold(src->bin);
        else {
            img->back->file=src->file; src->retain_file=1;
            if (!heap_can_alloc(PAGE_SIZE)) {rc=-ENOMEM_;goto fail;}
            scratch=kmalloc(MEM_PROCESS, PAGE_SIZE);
            if (!scratch) {rc=-ENOMEM_;goto fail;}
        }
    }
    for (unsigned i=0;i<eh.phnum;++i) {
        struct elf_phdr *ph=&load_phdrs[i];
        if (ph->type!=PT_LOAD_ || !ph->memsz) continue;
        uint32_t first = ph->vaddr & ~(uint32_t)(PAGE_SIZE - 1u);
        uint32_t last = (ph->vaddr + ph->memsz - 1u) & ~(uint32_t)(PAGE_SIZE - 1u);
        int write = (ph->flags & PF_W_) != 0;
        for (uint32_t page = first;; page += PAGE_SIZE) {
            unsigned ref=0;
            if (img->back && file_page(i,eh.phnum,page)) {
                if (img->back->count>=img->back->capacity) goto invalid;
                ref=++img->back->count;
                img->back->pages[ref-1].offset=ph->offset+page-ph->vaddr;
                if (scratch) {
                    rc=elf_read(src,img->back->pages[ref-1].offset,scratch,PAGE_SIZE);
                    if (rc) goto fail;
                    crypto_blake2b(img->back->pages[ref-1].digest,16,scratch,PAGE_SIZE);
                }
            }
            rc=image_page(img,page,write,0,ref);
            if (rc) goto fail;
            if (page == last)
                break;
        }
        uint32_t done = 0;
        while (done < ph->filesz) {
            uint32_t va = ph->vaddr + done;
            int idx = image_find(img, va);
            if (idx < 0)
                goto invalid;
            uint32_t off = va & (PAGE_SIZE - 1u);
            uint32_t chunk = PAGE_SIZE - off;
            if (chunk > ph->filesz - done)
                chunk = ph->filesz - done;
            if (!img->pages[idx].file_ref) {
                rc=elf_read(src,ph->offset+done,(void *)(img->pages[idx].pa+off),chunk);
                if (rc) goto fail;
            } else if (off || chunk!=PAGE_SIZE) goto invalid;
            done += chunk;
        }
        uint32_t zero = ph->filesz;
        while (zero < ph->memsz) {
            uint32_t va = ph->vaddr + zero;
            int idx = image_find(img, va);
            if (idx < 0)
                goto invalid;
            uint32_t off = va & (PAGE_SIZE - 1u);
            uint32_t chunk = PAGE_SIZE - off;
            if (chunk > ph->memsz - zero)
                chunk = ph->memsz - zero;
            memset((void *)(img->pages[idx].pa + off), 0, chunk);
            zero += chunk;
        }
    }
    uint32_t stack_base = USER_BASE + USER_SPAN - stack_pages * PAGE_SIZE;
    for (unsigned i = 0; i < stack_pages; ++i) {
        rc = image_page(img, stack_base + i * PAGE_SIZE, 1, 1,0);
        if (rc) goto fail;
    }
    if (!executable_entry || eh.entry < USER_BASE || eh.entry >= USER_BASE + USER_SPAN ||
        image_find(img, eh.entry & ~1u) < 0) {
        goto invalid;
    }
    img->entry = eh.entry;
    free(scratch);
    return 0;

invalid:
    rc=-EINVAL_;
fail:
    free(scratch);
    image_free(img);
    return rc;
}

/* Stage directly into physical pages of the new image. Never write through
 * the old process's user mapping; vectors and strings may span any number
 * of allocated stack pages. */
static int image_copy_out(struct elf_image *img, uint32_t va, const void *buffer, unsigned len)
{
    const uint8_t *src = buffer;
    while (len) {
        int idx = image_find(img, va);
        if (idx < 0 || !img->pages[idx].prot) return -EFAULT_;
        unsigned off = va & (PAGE_SIZE - 1), n = PAGE_SIZE - off;
        if (n > len) n = len;
        memcpy((void *)(img->pages[idx].pa + off), src, n);
        src += n; va += n; len -= n;
    }
    return 0;
}

static int elf_enter(struct trapframe *tf, struct elf_image *img,
                     const struct startup_args *args)
{
    uint32_t top = USER_BASE + USER_SPAN;
    memset(tf, 0, sizeof *tf);
    tf->sp_usr = top;
    tf->pc = img->entry & ~1u;
    tf->cpsr = (img->entry & 1u) ? 0x30u : 0x10u;
    if (!args) return 0;
    uint32_t env = top - args->env.used;
    uint32_t text = env - args->argv.used;
    uint32_t vector = (text - (args->argv.count + args->env.count + 2) * 4u) & ~7u;
    int rc = image_copy_out(img, env, args->env.text, args->env.used);
    if (!rc) rc = image_copy_out(img, text, args->argv.text, args->argv.used);
    if (rc) return rc;
    tf->r[0] = args->argv.count;
    tf->r[1] = vector;
    tf->r[2] = vector + 4 * (args->argv.count + 1);
    unsigned off = 0;
    for (unsigned i = 0; i <= args->argv.count; ++i) {
        uint32_t ptr = i < args->argv.count ? text + off : 0;
        rc = image_copy_out(img, vector + i*4, &ptr, sizeof ptr);
        if (rc) return rc;
        if (ptr) off += strlen(args->argv.text + off) + 1;
    }
    off = 0;
    for (unsigned i = 0; i <= args->env.count; ++i) {
        uint32_t ptr = i < args->env.count ? env + off : 0;
        rc = image_copy_out(img, tf->r[2] + i*4, &ptr, sizeof ptr);
        if (rc) return rc;
        if (ptr) off += strlen(args->env.text + off) + 1;
    }
    tf->sp_usr = vector;
    return 0;
}

static void name_copy(char *dst, const char *src)
{
    unsigned i = 0;
    if (src)
        for (; i + 1 < PROC_NAME && src[i]; ++i)
            dst[i] = src[i];
    dst[i] = 0;
}

/* Generic eager fork baseline. Copy each logical page to the same VA;
 * preserve swap ownership in the parent and publish only on full success.
 * No device-specific duplicate ownership and no kernel stack copying. */
static int proc_fork_current(struct proc *parent)
{
    struct proc *child = proc_alloc();
    if (!child) return -ENOMEM_;
    int rc = -ENOMEM_;
    child->kstack = proc_alloc_page(parent, MEM_STACK);
    if (!child->kstack) goto fail;
    child->l2_table = proc_alloc_page(parent, MEM_TABLE);
    if (!child->l2_table) goto fail;
    if (!user_pages_reserve(&child->user_pages, &child->page_capacity, parent->n_pages)) goto fail;
    child->anon_next = parent->anon_next;
    child->exec_file=parent->exec_file;
    if (child->exec_file) ++child->exec_file->refs;
    arch_mmu_flush();
    for (unsigned i = 0; i < parent->n_pages; ++i) {
        if (parent->user_pages[i].file_ref) {
            child->user_pages[i]=parent->user_pages[i];
            child->user_pages[i].pa=0;
            ++child->n_pages;
            continue;
        }
        uintptr_t source = parent->user_pages[i].pa;
        if (!source) { rc = -EFAULT_; goto fail; }
        uintptr_t pa = proc_alloc_page(parent, MEM_USER);
        if (!pa) { rc = -ENOMEM_; goto fail; }
        if (source & SWAPPED)
            rc = swap_load((unsigned)(source >> 1), (void *)pa);
        else {
            memcpy((void *)pa, (const void *)source, PAGE_SIZE);
            rc = 0;
        }
        if (rc < 0 || mmu_map_user(child->l2_table, parent->user_pages[i].va, pa,
                                   parent->user_pages[i].prot) < 0) {
            page_free(pa);
            if (rc >= 0) rc = -EFAULT_;
            goto fail;
        }
        child->user_pages[i] = parent->user_pages[i];
        child->user_pages[i].pa = pa;
        ++child->n_pages;
    }
    rc = fd_fork(child, parent);
    if (rc < 0) goto fail;
    child->pid = next_pid++;
    child->ppid = parent->pid;
    child->cred = parent->cred;
    child->tty = parent->tty;
    child->pgid = parent->pgid;
    /* The TTY seat owner is a kernel role, not inherited by subshells. */
    child->is_shell = 0;
    child->background = parent->background;
    child->disowned = parent->disowned;
    memcpy(child->name, parent->name, sizeof child->name);
    memcpy(child->cwd, parent->cwd, sizeof child->cwd);
    memcpy(child->sig_handler, parent->sig_handler, sizeof child->sig_handler);
    memcpy(child->sig_restorer, parent->sig_restorer, sizeof child->sig_restorer);
    child->sig_mask = parent->sig_mask;
    memcpy(child->sig_action_mask, parent->sig_action_mask, sizeof child->sig_action_mask);
    memcpy(child->sig_action_flags, parent->sig_action_flags, sizeof child->sig_action_flags);
    child->tf = (struct trapframe *)(child->kstack + PAGE_SIZE - sizeof *child->tf);
    memcpy(child->tf, parent->tf, sizeof *child->tf);
    child->tf->r[0] = 0;
    child->state = PROC_READY;
    proc_insert(child);
    return child->pid;
fail:
    fd_close_all(child);
    free_user_pages(child);
    if (child->kstack) page_free(child->kstack);
    free(child);
    return rc;
}

static int spawn_image(struct elf_image *img, int tty, int ppid, const char *name, int is_shell,
                       struct proc *parent, const struct startup_args *args)
{
    struct proc *p = proc_alloc();
    if (!p) {
        image_free(img);
        return -ENOMEM_;
    }
    uintptr_t kstack = proc_alloc_page(NULL, MEM_STACK);
    if (!kstack) {
        image_free(img);
        free(p);
        return -ENOMEM_;
    }
    p->kstack = kstack;
    p->tf = (struct trapframe *)(kstack + PAGE_SIZE - sizeof *p->tf);
    int entry_rc = elf_enter(p->tf, img, args);
    if (entry_rc) {
        image_free(img); page_free(kstack); free(p); return entry_rc;
    }
    p->l2_table = img->l2;
    p->n_pages = img->n_pages;
    p->user_pages = img->pages;
    p->page_capacity = img->capacity;
    p->exec_file=img->back;
    p->pid = next_pid++;
    p->execed = 1;
    p->ppid = ppid;
    if (parent) p->cred = parent->cred;
    p->is_shell = (uint8_t)(is_shell != 0);
    name_copy(p->name, name ? name : "elf");
    fd_stdio(p, tty);
    p->pgid = parent && !parent->is_shell ? parent->pgid : p->pid;
    if (parent) {
        p->background = parent->background;
        if (parent->is_shell && parent->join_pgid) {
            struct proc *leader = proc_by_pid(parent->join_pgid);
            if (leader && leader->ppid == parent->pid) {
                p->pgid = leader->pgid;
                p->background = leader->background;
            }
            parent->join_pgid = 0;
        }
        p->disowned = parent->disowned;
        for (unsigned i = 1; i < NSIG; i++)
            if (parent->sig_handler[i] == 1) p->sig_handler[i] = 1;
        if (parent->is_shell && parent->launch_id) {
            p->job_id = parent->launch_id;
            p->background = 1;
            parent->launch_id = 0;
        }
        p->tty = parent->tty;
        memcpy(p->cwd, parent->cwd, sizeof p->cwd);
        if (fd_inherit(p, parent) < 0)
            fd_stdio(p, parent->tty);
    } else {
        strcpy(p->cwd, "/tmp");
    }
    memset(img, 0, sizeof *img);
    p->state = PROC_READY;
    proc_insert(p);
    return p->pid;
}

__attribute__((noinline, used)) int proc_create_elf_mem(const void *elf, unsigned elf_size,
                                                       unsigned stack_pages, int tty,
                                                       const char *name)
{
    if (!elf || !elf_size)
        return -EINVAL_;
    struct elf_reader src = {.mem = elf, .mem_len = elf_size};
    int rc = elf_load(&src, stack_pages, &load_tmp);
    if (rc)
        return rc;
    return spawn_image(&load_tmp, tty, current ? current->pid : 0,
                       name, tty >= 0 ? 1 : 0, NULL, NULL);
}

static const char *base_name(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/')
            base = p + 1;
    return *base ? base : "elf";
}

static int load_elf_path(const struct proc *owner, const char *cwd, const char *path, unsigned stack_pages)
{
    char rooted[PATH_CAP], native[PATH_CAP];
    if (!path || !*path || !vfs_canon(cwd, path, rooted)) return -EINVAL_;
    if (!path_allowed(owner, rooted, 0)) return -EACCES_;
    if (bin_path(rooted)) {
        struct bin_image *file = bin_lookup(rooted);
        if (!file) return !strcmp(rooted, "/bin") ? -EISDIR_ : -ENOENT_;
        struct elf_reader reader = {.bin = file, .file_len = file->size};
        return elf_load(&reader, stack_pages, &load_tmp);
    }
    int rc = vfs_lookup(cwd, path, rooted, native);
    if (rc) return rc;
    fs_init();
    if (!heap_can_alloc(sizeof(FIL))) return -ENOMEM_;
    FIL *file=kmalloc(MEM_PROCESS, sizeof *file);
    if (!file) return -ENOMEM_;
    memset(file,0,sizeof *file);
    FRESULT fr=f_open(file,native,FA_READ);
    if (fr) {free(file); return fs_errno(fr);}
    struct elf_reader reader={.file=file,.file_len=(unsigned)f_size(file)};
    rc=elf_load(&reader,stack_pages,&load_tmp);
    if (!reader.retain_file) {(void)f_close(file); free(file);}
    return rc;
}

int proc_validate_app(struct bin_image *image)
{
    struct elf_reader reader = {.bin = image, .file_len = image->size};
    int rc = elf_load(&reader, 2, &load_tmp);
    if (!rc) image_free(&load_tmp);
    return rc;
}

static int spawn_elf_path(const char *cwd, const char *path, unsigned stack_pages, int tty,
                          int ppid, struct proc *parent, const struct startup_args *args)
{
    int pages = startup_stack_pages(stack_pages, args);
    if (pages < 0) return pages;
    int rc = load_elf_path(parent, cwd, path, (unsigned)pages);
    if (rc) return rc;
    return spawn_image(&load_tmp, tty, ppid, base_name(path), 0, parent, args);
}

__attribute__((noinline, used)) int proc_spawn_path(const char *path, unsigned stack_pages,
                                                    int tty, int ppid)
{
    if (!path) return -EINVAL_;
    struct proc *owner=ppid?proc_by_pid(ppid):NULL;
    int rc = prepare_args(base_name(path), 0, 0);
    if (!rc) rc=pios_account_environment(owner?owner->cred.uid:0,startup_account_pair);
    if (!rc) rc = spawn_elf_path("/tmp", path, stack_pages, tty, ppid, NULL, &startup);
    /* Keep shortcut-owned stdio, not the launching shell's redirections. */
    if(rc>0 && owner) proc_by_pid(rc)->cred=owner->cred;
    reset_startup();
    return rc;
}

static int exec_elf_path(struct proc *p, const char *path)
{
    int pages = startup_stack_pages(2, &startup);
    if (pages < 0) return pages;
    int rc = load_elf_path(p, p->cwd, path, (unsigned)pages);
    if (rc) return rc;
    struct trapframe next;
    rc = elf_enter(&next, &load_tmp, &startup);
    if (rc) {image_free(&load_tmp);return rc;}
    mmu_switch_user(0);
    free_user_pages(p);
    p->l2_table = load_tmp.l2;
    p->n_pages = load_tmp.n_pages;
    p->user_pages = load_tmp.pages;
    p->page_capacity = load_tmp.capacity;
    p->exec_file=load_tmp.back;
    name_copy(p->name, base_name(path));
    p->execed = 1;
    memcpy(p->tf, &next, sizeof next);
    memset(&load_tmp, 0, sizeof load_tmp);
    p->sig_suspended = 0;
    p->blocked = p->waiting_ticket[0] = 0;
    p->waiting_pid = 0;
    for (unsigned i = 1; i < NSIG; i++)
        if (p->sig_handler[i] != 1) p->sig_handler[i] = 0;
    memset(p->sig_restorer, 0, sizeof p->sig_restorer);
    memset(p->sig_action_mask, 0, sizeof p->sig_action_mask);
    memset(p->sig_action_flags, 0, sizeof p->sig_action_flags);
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (p->fds[fd].flags & FD_CLOEXEC) fd_close(p, fd);
    mmu_switch_user(p->l2_table);
    return 0;
}

__attribute__((noinline, used)) int proc_create_user(const void *code, unsigned code_size,
                                              unsigned stack_pages, uint32_t entry_offset)
{
    if (!code || !code_size || !stack_pages || stack_pages > 8)
        return -1;
    if ((entry_offset & ~1u) >= code_size)
        return -1;
    if (code_size > USER_SPAN - stack_pages * PAGE_SIZE)
        return -1;
    unsigned code_pages = (code_size + PAGE_SIZE - 1u) / PAGE_SIZE;
    if (code_pages + stack_pages > USER_SPAN / PAGE_SIZE)
        return -1;
    struct proc *p = proc_alloc();
    if (!p)
        return -1;
    p->kstack = proc_alloc_page(NULL, MEM_STACK);
    p->l2_table = proc_alloc_page(NULL, MEM_TABLE);
    if (!p->kstack || !p->l2_table) {
        if (p->kstack)
            page_free(p->kstack);
        mmu_l2_free(p->l2_table);
        free(p);
        return -1;
    }
    if (!user_pages_reserve(&p->user_pages, &p->page_capacity, code_pages + stack_pages))
        goto fail;
    const uint8_t *src = (const uint8_t *)code;
    for (unsigned i = 0; i < code_pages; ++i) {
        uintptr_t pa = proc_alloc_page(NULL, MEM_USER);
        uint32_t va = USER_BASE + i * PAGE_SIZE;
        if (!pa || mmu_map_user(p->l2_table, va, pa, 0) < 0) {
            if (pa)
                page_free(pa);
            goto fail;
        }
        unsigned chunk = code_size - i * PAGE_SIZE;
        if (chunk > PAGE_SIZE)
            chunk = PAGE_SIZE;
        memcpy((void *)pa, src + i * PAGE_SIZE, chunk);
        p->user_pages[p->n_pages].pa = pa;
        p->user_pages[p->n_pages].va = va;
        p->user_pages[p->n_pages].prot = 0;
        p->user_pages[p->n_pages].refault=0;
        p->user_pages[p->n_pages].file_ref=0;
        ++p->n_pages;
    }
    uint32_t stack_base = USER_BASE + USER_SPAN - stack_pages * PAGE_SIZE;
    for (unsigned i = 0; i < stack_pages; ++i) {
        uintptr_t pa = proc_alloc_page(NULL, MEM_USER);
        uint32_t va = stack_base + i * PAGE_SIZE;
        if (!pa || mmu_map_user(p->l2_table, va, pa, 1) < 0) {
            if (pa)
                page_free(pa);
            goto fail;
        }
        p->user_pages[p->n_pages].pa = pa;
        p->user_pages[p->n_pages].va = va;
        p->user_pages[p->n_pages].prot = 1;
        p->user_pages[p->n_pages].refault=0;
        p->user_pages[p->n_pages].file_ref=0;
        ++p->n_pages;
    }
    p->pid = next_pid++;
    p->ppid = current ? current->pid : 0;
    fd_stdio(p, -1);
    name_copy(p->name, "user");
    strcpy(p->cwd, "/tmp");
    p->state = PROC_READY;
    p->tf = (struct trapframe *)(p->kstack + PAGE_SIZE - sizeof *p->tf);
    memset(p->tf, 0, sizeof *p->tf);
    p->tf->sp_usr = USER_BASE + USER_SPAN;
    p->tf->pc = USER_BASE + (entry_offset & ~1u);
    p->tf->cpsr = (entry_offset & 1u) ? 0x30u : 0x10u;
    proc_insert(p);
    return p->pid;

fail:
    free_user_pages(p);
    page_free(p->kstack);
    free(p);
    return -1;
}

__attribute__((noinline, used)) int proc_kill(int pid, int sig)
{
    if (sig <= 0 || sig >= NSIG)
        return -22;
    struct proc *p = proc_by_pid(pid);
    if (!p || p->state == PROC_ZOMBIE)
        return -3;
    if (sig == SIGCONT || sig == SIGKILL) {
        p->sig_pending &= ~((1u << SIGSTOP) | (1u << SIGTSTP) | (1u << SIGTTIN));

        if (p->state == PROC_STOPPED) {
            p->state = PROC_READY;
            p->wait_stop = 0;
            if (sig == SIGCONT) {
                p->wait_cont = 1;
                struct proc *parent = proc_by_pid(p->ppid);
                if (parent) {
                    if (!(parent->sig_action_flags[SIGCHLD] & PIOS_SA_NOCLDSTOP)) parent->sig_pending |= 1u << SIGCHLD;
                    if (parent->state == PROC_BLOCKED) parent->state = PROC_READY;
                }
            }
        }
        if (sig == SIGCONT && !p->sig_handler[sig]) return 0;
    }
    if (sig == SIGSTOP || ((sig == SIGTSTP || sig == SIGTTIN || sig == 22) && !p->sig_handler[sig] && !(p->sig_mask & (1u << sig)))) {
        struct ttybuf *screen_tty = find_tty(p->tty);
        if (screen_tty && screen_tty->pty) pty_leave_alt(screen_tty->pty, p->pid);
        if (p->state != PROC_STOPPED) { p->wait_stop = sig; p->wait_cont = 0; }
        p->state = PROC_STOPPED;
        struct proc *parent = proc_by_pid(p->ppid);
        if (parent) {
            if (!(parent->sig_action_flags[SIGCHLD] & PIOS_SA_NOCLDSTOP)) parent->sig_pending |= 1u << SIGCHLD;
            if (parent->state == PROC_BLOCKED) parent->state = PROC_READY;
        }
        return 0;
    }
    if (p->sig_handler[sig] == 1 || (sig == SIGWINCH && !p->sig_handler[sig])) return 0;
    p->sig_pending |= 1u << sig;
    if (p->state == PROC_BLOCKED)
        p->state = PROC_READY;
    return 0;
}

static void signal_group(int tty, int pgid, int sig)
{
    if (pgid <= 0) return;
    for (struct proc *p = procs; p; p = p->next)
        if (p->tty == tty && p->pgid == pgid)
            proc_kill(p->pid, sig);
}

void proc_signal_group_member(int pid,int sig)
{
    struct proc *p=proc_by_pid(pid);
    if(p) signal_group(p->tty,p->pgid,sig);
}

void proc_suspend_group(int pid)
{
    struct proc *p = proc_by_pid(pid);
    if (p) signal_group(p->tty, p->pgid, SIGTSTP);
}

void proc_resume_group(int pid)
{
    struct proc *p = proc_by_pid(pid);
    if (p) signal_group(p->tty, p->pgid, SIGCONT);
}

void proc_interrupt_group(int pid)
{
    struct proc *p = proc_by_pid(pid);
    if (p) signal_group(p->tty, p->pgid, SIGINT);
}

__attribute__((noinline, used)) int proc_wait(int pid, int *status)
{
    struct proc *p = proc_by_pid(pid);
    if (!p || p->state != PROC_ZOMBIE)
        return -1;
    if (status)
        *status = p->exit_status;
    proc_reap(p);
    return pid;
}

static struct proc *pick_next(void)
{
    struct proc *first = NULL;
    for (struct proc *p = procs; p; p = p->next) {
        if (p->state == PROC_BLOCKED && p->sleeping && (int32_t)(uptime_ms - p->wake_ms) >= 0)
            p->state = PROC_READY;
        if (p->state != PROC_READY || (dispatch_tty >= 0 && p->tty != dispatch_tty))
            continue;
        if (p->pid > dispatch_after) return p;
        if (!first) first = p;
    }
    return first;
}

static uint32_t mask_valid(uint32_t mask)
{
    return mask & ~((1u << SIGKILL) | (1u << SIGSTOP) | 1u);
}
static uint32_t deliverable(const struct proc *p)
{
    return p->sig_pending & ~p->sig_mask;
}
static uint32_t caught_signals(const struct proc *p)
{
    uint32_t pending = deliverable(p);
    for (unsigned sig = 1; sig < NSIG; ++sig) {
        uintptr_t handler = p->sig_handler[sig];
        if (handler == 1 || (!handler && (sig == SIGCHLD || sig == SIGCONT || sig == SIGWINCH)))
            pending &= ~(1u << sig);
    }
    return pending;
}
static void deliver_signals(struct proc *p)
{
    if (!p || !p->tf)
        return;
    while (deliverable(p) && p->state != PROC_ZOMBIE) {
        int sig = 0;
        for (int s = 1; s < NSIG; ++s) {
            if (deliverable(p) & (1u << s)) {
                sig = s;
                break;
            }
        }
        if (!sig)
            break;
        p->sig_pending &= ~(1u << sig);
        if (p->sig_handler[sig] == 1) continue;
        if (sig != SIGKILL && p->sig_handler[sig]) {
            uint32_t sp = (p->tf->sp_usr - (uint32_t)sizeof(struct sigframe)) & ~7u;
            if (!user_range_ok(p, sp, (uint32_t)sizeof(struct sigframe), 1)) {
                p->term_sig = SIGSEGV;
                proc_terminate(p, 128 + SIGSEGV);
                return;
            }
            struct sigframe *frame = (struct sigframe *)(uintptr_t)sp;
            memcpy(&frame->tf, p->tf, sizeof *p->tf);
            frame->mask = p->sig_suspended ? p->suspend_mask : p->sig_mask;
            p->sig_suspended = 0;
            p->sig_mask = mask_valid(p->sig_mask | p->sig_action_mask[sig] |
                         ((p->sig_action_flags[sig] & PIOS_SA_NODEFER) ? 0 : (1u << sig)));
            p->tf->sp_usr = sp;
            p->tf->r[0] = (uint32_t)sig;
            p->tf->lr_usr = p->sig_restorer[sig];
            uint32_t handler = (uint32_t)p->sig_handler[sig];
            if (p->sig_action_flags[sig] & PIOS_SA_RESETHAND) {
                p->sig_handler[sig] = p->sig_restorer[sig] = 0;
                p->sig_action_mask[sig] = p->sig_action_flags[sig] = 0;
            }
            p->tf->pc = handler & ~1u;
            if (handler & 1u)
                p->tf->cpsr |= 0x20u;
            else
                p->tf->cpsr &= ~0x20u;
            return;
        }
        if (sig == SIGTSTP || sig == SIGTTIN || sig == 22) {
            proc_kill(p->pid, sig);
            return;
        }
        if (sig != SIGCHLD && sig != SIGCONT && sig != SIGWINCH) { p->term_sig = sig; proc_terminate(p, 128 + sig); }
    }
}

int log_cursor(const char *arg, char *out);

static int copy_reply(struct proc *p, const char *text, uint32_t va, uint32_t cap)
{
    if (!va || !cap)
        return -EINVAL_;
    unsigned n = (unsigned)strlen(text);
    if (n >= cap)
        return -ENOSPC_;
    if (copy_to_user(p, va, text, n + 1))
        return -EFAULT_;
    return 0;
}

static const char *fs_command(unsigned op)
{
    switch (op) {
    case FSLOG_LS:
        return "ls";
    case FSLOG_CAT:
        return "cat";
    case FSLOG_WRITE:
        return "write";
    case FSLOG_TOUCH:
        return "touch";
    case FSLOG_MKDIR:
        return "mkdir";
    case FSLOG_RM:
        return "rm";
    case FSLOG_RMDIR:
        return "rmdir";
    case FSLOG_CD:
        return "cd";
    case FSLOG_CP:
        return "cp";
    case FSLOG_MV:
        return "mv";
    case FSLOG_MOUNT:
        return "mount";
    case FSLOG_UMOUNT:
        return "umount";
    default:
        return NULL;
    }
}

static void fs_log(unsigned op, int code)
{
    char pts[15] = "pts0";
    unsigned vt = tty_vt_number(current->tty);
    if (vt) snprintf(pts, sizeof pts, "tty%u", vt);
    else if (current->tty >= TTY_FIRST_TAB)
        snprintf(pts, sizeof pts, "pts%u", (unsigned)current->tty - TTY_REMOTE);
    const char *suffix = pts;
    if (op == FSLOG_UNKNOWN) {
        char source[20];
        snprintf(source, sizeof source, "sh.%s", suffix);
        klog(source, "unknown command", "ENOENT");
        return;
    }
    const char *cmd = fs_command(op);
    if (!cmd)
        return;
    if (op == FSLOG_LS || op == FSLOG_CAT) {
        if (code >= 0)
            return;
    } else if (code == 2) {
        return;
    }
    const char *status = code == 0   ? "OK"
                         : code == 1 ? "queued: jobs"
                                     : errno_text(code);
    char source[20];
    snprintf(source, sizeof source, "fs.%s", suffix);
    klog(source, cmd, status);
}

/* Walking the parent wait chain prevents an unrelated USR process or tty
 * from claiming another terminal's foreground or collecting its result. */
static int controls_terminal(const struct proc *p)
{
    if (!find_tty(p->tty)) return 0;
    int tty = p->tty;
    for (unsigned i = 0; i < proc_count; i++) {
        if (p->is_shell && !p->ppid) return 1;
        struct proc *parent = proc_by_pid(p->ppid);
        if (!parent || parent->tty != tty || !parent->blocked || parent->waiting_pid != p->pid)
            break;
        p = parent;
    }
    return 0;
}
static void capture_foreground(struct proc *p, const char *id)
{
    if (!controls_terminal(p) || find_tty(p->tty)->pty) return;
    struct ttybuf *t = find_tty(p->tty);
    if (t->job_live) {
        if (t->job_pid == t->job_parent && !p->is_shell) {
            t->job_pid = p->pid;
            t->foreground_pgid = p->pgid;
        }
        return;
    }
    strcpy(t->job, id);
    t->foreground_pgid = p->pgid;
    t->job_pid = p->pid;
    t->job_parent = p->is_shell ? p->pid : p->ppid;
    t->job_live = 1;
    t->job_status = 0;
    t->job_len = t->out_len < sizeof t->job_out ? t->out_len : sizeof t->job_out - 1;
    memcpy(t->job_out, t->out, t->job_len);
    t->job_out[t->job_len] = 0;
}

static void capture_sliced_child(struct proc *p)
{
    if (p->is_shell || !p->ppid || !controls_terminal(p) ||
        deferred_sequence >= 0x80000000u)
        return;
    char id[NET_TICKET + 1];
    snprintf(id, sizeof id, "%08x", (unsigned)(0x80000000u | deferred_sequence));
    ++deferred_sequence;
    capture_foreground(p, id);
}

/* A timer IRQ can let SPAWN's child block before the parent enters WAIT.
 * In that ordering the final waiting parent, not the child, claims the tty. */
static void capture_waiting_child(struct proc *parent)
{
    for (unsigned i = 0; parent->waiting_pid && i < proc_count; i++) {
        struct proc *child = proc_by_pid(parent->waiting_pid);
        if (!child || child->ppid != parent->pid) return;
        if (child->state == PROC_READY && child->cpu_ticks) {
            capture_sliced_child(child);
            return;
        }
        if (!child->blocked) return;
        if ((child->tf->r[7] == SYS_WRITE) || waiting_input(child)) { capture_sliced_child(child); return; }
        if (child->waiting_ticket[0]) {
            capture_foreground(child, child->waiting_ticket);
            return;
        }
        parent = child;
    }
}

static int net_service(struct proc *p, unsigned op, uint32_t in_va, uint32_t out_va,
                       uint32_t cap)
{
    char arg[PROC_PATH] = {0}, out[MSG];
    if (op != NET_OP_INFO && op != NET_OP_PING_STATUS) {
        int rc = copy_string_from_user(p, in_va, arg, sizeof arg);
        if (rc) return rc;
    }
    if (op == NET_OP_PKG_SYNC || op == NET_OP_ECHO || op == NET_OP_PING || op == NET_OP_GET || op == NET_OP_GSM || op == NET_OP_CANCEL || op == NET_OP_PKG_INSTALL || op == NET_OP_PKG_UPDATE || op == NET_OP_PKG_LIST || op == NET_OP_SPEEDTEST) {
        unsigned n = op == NET_OP_CANCEL ? 3 : sizeof "queued 12345678";
        if (cap < n) return -ENOSPC_;
        if (!user_range_ok(p, out_va, n, 1)) return -EFAULT_;
    }
    if (op == NET_OP_WAIT || op == NET_OP_PKG_WATCH) {
        if (!cap) return -EINVAL_;
        if (!user_range_ok(p, out_va, cap < MSG ? cap : MSG, 1)) return -EFAULT_;
    }
    int rc = net_call(p->pid, 0, op, arg, out);
    if ((op == NET_OP_WAIT || op == NET_OP_PKG_WATCH) && rc == -EAGAIN_) {
        strcpy(p->waiting_ticket, arg);
        capture_foreground(p, arg);
    }
    return rc ? rc : copy_reply(p, out, out_va, cap);
}

static int task_service(unsigned op, const char *name)
{
    if (op != TASK_OP_STOP && op != TASK_OP_START)
        return -EINVAL_;
    for (int i = TASK_LCD; i <= TASK_NET; ++i) {
        if (!strcmp(tasks[i].name, name)) {
            tasks[i].paused = op == TASK_OP_STOP;
            if (i == TASK_NET && tasks[i].paused) net_offline();
            klog("sched", op == TASK_OP_STOP ? "stop" : "start", tasks[i].name);
            return 0;
        }
    }
    return -EINVAL_;
}

#ifndef PIOS_PAN
static const char *bt_state(enum bt_arch_state state)
{
    switch (state) {
    case BT_ARCH_UNAVAILABLE: return "unavailable";
    case BT_ARCH_WAIT: return "waiting";
    case BT_ARCH_BUSY: return "connecting";
    case BT_ARCH_CONNECTED: return "connected";
    case BT_ARCH_STOPPING: return "disconnecting";
    case BT_ARCH_PAUSED: return "paused";
    case BT_ARCH_UNKNOWN: return "link state unknown";
    }
    return "unavailable";
}
#endif

static int bt_service(struct proc *p, unsigned op, uint32_t out_va, unsigned cap, unsigned index)
{
#ifdef PIOS_PAN
    if (op != BT_OP_STATUS && op != BT_OP_LIST && op != BT_OP_PAIRED &&
        op != BT_OP_STATS && op != BT_OP_RADIO && op != BT_OP_REGS && op != BT_OP_CM4 &&
        op != BT_OP_HWREGS && op != BT_OP_FALLBACK && op != BT_OP_AUDIO_STATUS && !tty_local_control(p))
        return -EPERM_;
    char result[MSG];
    int rc = pan_control(op, index, result);
    return rc ? rc : copy_reply(p, result, out_va, cap);
#else
    (void)index;
    if (op > BT_OP_RESUME)
        return -EINVAL_;
    /* Observation is useful over the bridge, but remote clients must not
     * pause or reset the very link that carries their replies. */
    if (op != BT_OP_STATUS && !tty_local_control(p))
        return -EPERM_;
    struct bt_menu_status s = channel_bt_status();
    if (op == BT_OP_STATUS) {
        char out[MSG];
        if (channel_listener(out, sizeof out)) return copy_reply(p, out, out_va, cap);
        if (s.arch == BT_ARCH_UNAVAILABLE)
            strcpy(out, "BT unavailable");
        else {
            char reason[30], rx[28];
            if (s.last_disconnect)
                snprintf(reason, sizeof reason, "%u%s", (unsigned)s.last_disconnect,
                         s.last_disconnect == 8 ? " (timeout)" : "");
            else
                strcpy(reason, "-");
            if (s.arch == BT_ARCH_CONNECTED)
                snprintf(rx, sizeof rx, "%u ms", (unsigned)s.rx_idle_ms);
            else
                strcpy(rx, "-");
            snprintf(out, sizeof out, "BT %s\nAttempts %u\nDisconnect %s\nRX idle %s\nMax poll gap %u ms",
                     bt_state(s.arch), (unsigned)s.attempts, reason, rx,
                     (unsigned)s.max_poll_gap_ms);
        }
        return copy_reply(p, out, out_va, cap);
    }
    if (s.arch == BT_ARCH_UNAVAILABLE)
        return -ENODEV_;

    enum bt_menu_action action;
    const char *event;
    if (op == BT_OP_RECONNECT) {
        action = BT_MENU_RECONNECT;
        event = "reconnect";
    } else if (op == BT_OP_PAUSE) {
        action = BT_MENU_PAUSE;
        event = "pause";
    } else {
        action = BT_MENU_CONNECT;
        event = "resume";
    }
    if (!channel_bt_do(action, sys_timer_ms()))
        return -EBUSY_;
    klog("bt", event, "requested");
    return 0;
#endif
}

static int wm_control(struct proc *p,unsigned op,uint32_t arg)
{
    if(wm_owner!=p->pid)return -EACCES_;
    if(op==WMIO_WAIT) {
        if(arg!=UINT32_MAX && arg>INT32_MAX)return -EINVAL_;
        unsigned flags=wm_events();
        if(flags || !arg) { p->sleeping=0; return flags; }
        if(arg!=UINT32_MAX) {
            if(!p->sleeping) { p->wake_ms=uptime_ms+arg; p->sleeping=1; }
            if((int32_t)(uptime_ms-p->wake_ms)>=0){ p->sleeping=0; return 0; }
        }
        return -EAGAIN_;
    }
    if(op==WMIO_NEXT) {
        struct wm_client r;
        if(copy_from_user(p,arg,&r,sizeof r))return -EFAULT_;
        int rc=wm_next(&r);
        if(rc>0 && copy_to_user(p,arg,&r,sizeof r))return -EFAULT_;
        return rc;
    }
    if(op==WMIO_ACTIVATION)return wm_take_activation();
    if(op==WMIO_FOCUS)return wm_focus(arg);
    if(op==WMIO_DIRECT)return wm_direct(arg);
    if(op==WMIO_GEOMETRY)return wm_published_geometry((int)arg);
    if(op==WMIO_COPY) {
        struct wm_copy r;
        if(copy_from_user(p,arg,&r,sizeof r))return -EFAULT_;
        if(wm_published_geometry((int)r.pid)<0)return -ENOENT_;
        unsigned bytes=wm_copy_bytes(&r);
        if(!bytes)return -EINVAL_;
        if(!user_range_ok(p,(uintptr_t)r.pixels,bytes,1))return -EFAULT_;
        return wm_copy(&r);
    }
    if(op==WMIO_KEY) {
        struct input_event key;
        if(copy_from_user(p,arg,&key,sizeof key))return -EFAULT_;
        return wm_send_key(&key);
    }
    if(op==WMIO_SIGNAL) {
        struct wm_signal s;
        if(copy_from_user(p,arg,&s,sizeof s))return -EFAULT_;
        return wm_signal(&s);
    }
    return -ENOTTY_;
}

static void block_current(void)
{
    if (current) {
        current->blocked = 1;
        current->state = PROC_BLOCKED;
    }
}

/* Pipeline members are siblings. Retain the leader until the last stage
 * exits so the job id and terminal group remain stable even for echo | cat. */
static int group_state(const struct proc *leader)
{
    if (leader->pgid != leader->pid) return leader->state;
    int state = PROC_ZOMBIE;
    for (struct proc *p = procs; p; p = p->next) {
        if (p->ppid != leader->ppid || p->pgid != leader->pgid) continue;
        if (p->state == PROC_STOPPED) state = PROC_STOPPED;
        else if (p->state != PROC_ZOMBIE) return p->state;
    }
    return state;
}

static int wait_user(struct proc *p, int pid, uint32_t status_va, unsigned options, int scan)
{
    struct proc *child = NULL;
    int state = PROC_READY;
    for (struct proc *c = procs; c; c = c->next) {
        if (c->ppid != p->pid)
            continue;
        if (pid > 0 && c->pid != pid)
            continue;
        int cs = p->is_shell ? group_state(c) : (int)c->state;
        if (!child) { child = c; state = cs; }
        if (!scan || pid > 0 || cs == PROC_ZOMBIE || (p->is_shell && cs == PROC_STOPPED)) {
            child = c; state = cs; break;
        }
    }
    if (!child)
        return -ECHILD_;
    if (state == PROC_STOPPED && p->is_shell) {
        int status = -SIGTSTP;
        if (status_va && copy_to_user(p, status_va, &status, 4)) return -EFAULT_;
        return child->pid;
    }
    if (state != PROC_ZOMBIE) {
        if (options & WAIT_NOHANG) return 0;
        p->waiting_pid = child->pid;
        return -EAGAIN_;
    }
    if (status_va) {
        int status = child->exit_status;
        if (p->is_shell)
            for (struct proc *m = child->next; m; m = m->next)
                if (m->ppid == p->pid && m->pgid == child->pid) status = m->exit_status;
        if (copy_to_user(p, status_va, &status, 4))
            return -EFAULT_;
    }
    int cpid = child->pid;
    if (p->is_shell)
        for (struct proc *m = child->next, *next; m; m = next) {
            next = m->next;
            if (m->ppid == p->pid && m->pgid == cpid) proc_reap(m);
        }
    proc_reap(child);
    return cpid;
}

/* POSIX wait is intentionally separate from the legacy shell's grouped wait.
 * Reap precisely one selected child, and report each stop/continue once. */
static int wait_posix(struct proc *p, int pid, uint32_t status_va, unsigned options)
{
    if (options & ~(WAIT_NOHANG | WAIT_UNTRACED | WAIT_CONTINUED) || pid == INT32_MIN)
        return -EINVAL_;
    int found = 0;
    for (struct proc *c = procs; c; c = c->next) {
        if (c->ppid != p->pid || (pid > 0 && c->pid != pid) ||
            (pid == 0 && c->pgid != p->pgid) || (pid < -1 && c->pgid != -pid))
            continue;
        found = 1;
        int status, event;
        if (c->state == PROC_ZOMBIE) {
            status = c->term_sig ? c->term_sig : (c->exit_status & 255) << 8;
            event = 0;
        } else if ((options & WAIT_UNTRACED) && c->wait_stop) {
            status = (c->wait_stop << 8) | 0x7f;
            event = 1;
        } else if ((options & WAIT_CONTINUED) && c->wait_cont) {
            status = 0xffff;
            event = 2;
        } else continue;
        if (status_va && copy_to_user(p, status_va, &status, sizeof status)) return -EFAULT_;
        int id = c->pid;
        if (event == 0) {
            p->children_user_ms += c->cpu_ms - c->cpu_system_ms + c->children_user_ms;
            p->children_system_ms += c->cpu_system_ms + c->children_system_ms;
            proc_reap(c);
        }
        else if (event == 1) c->wait_stop = 0;
        else c->wait_cont = 0;
        return id;
    }
    if (!found) return -ECHILD_;
    return (options & WAIT_NOHANG) ? 0 : -EAGAIN_;
}

static int set_process_group(struct proc *caller, int pid, int pgid)
{
    if (pid < 0 || pgid < 0) return -EINVAL_;
    struct proc *p = pid ? proc_by_pid(pid) : caller;
    if (!p || p->state == PROC_ZOMBIE || (p != caller && p->ppid != caller->pid)) return -3;
    if (p != caller && p->execed) return -EACCES_;
    if (caller->tty != p->tty) return -EPERM_;
    if (!pgid) pgid = p->pid;
    if (pgid != p->pid) {
        struct proc *q;
        for (q = procs; q; q = q->next)
            if (q->pgid == pgid && q->tty == p->tty && q->state != PROC_ZOMBIE) break;
        if (!q) return -EPERM_;
    }
    p->pgid = pgid;
    return 0;
}

static int job_control(int op, unsigned id, unsigned address)
{
    if (!current->is_shell) return -EPERM_;
    if (op == JOB_JOIN) {
        struct proc *leader = proc_by_pid(id);
        if (id && (!leader || leader->ppid != current->pid || leader->pgid != leader->pid))
            return -ECHILD_;
        current->join_pgid = id;
        return 0;
    }
    if (op == JOB_PREPARE) {
        current->launch_id = id;
        return 0;
    }
    if (op != JOB_QUERY) {
        struct proc *leader = proc_by_pid(id);
        if (!leader || leader->ppid != current->pid) return -ECHILD_;
        if (op == JOB_DISOWN) {
            leader->job_id = 0;
            for (struct proc *p = procs; p; p = p->next)
                if (p->pgid == leader->pgid) p->disowned = 1;
            return 0;
        }
        if (op == JOB_SIGNAL) {
            if (!address || address >= NSIG) return -EINVAL_;
            signal_group(current->tty, leader->pgid, address);
            return 0;
        }
        if (op == JOB_TRACK) leader->job_id = address;
        else if (op != JOB_FG && op != JOB_BG) return -EINVAL_;
        for (struct proc *p = procs; p; p = p->next)
            if (p->pgid == leader->pgid && p->tty == current->tty)
                p->background = op != JOB_FG;
        if (op != JOB_TRACK) signal_group(current->tty, leader->pgid, SIGCONT);
        return 0;
    }
    struct proc *job = NULL;
    for (struct proc *p = procs; p; p = p->next)
        if (p->ppid == current->pid && p->job_id > id &&
            (!job || p->job_id < job->job_id)) job = p;
    if (!job) return 0;
    struct job_info info = {job->job_id, job->pid, group_state(job), {0}};
    name_copy(info.name, job->name);
    return copy_to_user(current, address, &info, sizeof info) ? -EFAULT_ : 1;
}

static int terminal_ioctl(unsigned fd, unsigned op, uint32_t va)
{
    if (fd >= MAX_FDS || !current->fds[fd].type) return -EBADF_;
    struct ttybuf *t = find_tty(current->tty);
    if (!t || current->fds[fd].type != FD_CONSOLE) return -25;
    if (op == TIOCGPTY && !t->pty) return 0;
    struct pty *p = find_keypad(current->tty);
    if (!p) p = t->pty;
    if (!p) return -25; /* ENOTTY */
    struct termios attr;
    struct winsize size;
    switch (op) {
    case TIOCGPTY: return 1;
    case TIOCWAITSTORAGE:
        if (!tty_vt_number(current->tty) || !current->is_shell || current->ppid)
            return -EPERM_;
        return tmp_mount_pending() ? -EAGAIN_ : 0;
    case TIOCSLOCALBIND: {
        unsigned vt=tty_vt_number(current->tty);
        if(!vt || !current->is_shell || current->ppid)return -EPERM_;
        struct local_bind b;
        if(copy_from_user(current,va,&b,sizeof b))return -EFAULT_;
        if(b.key!='0')return -EINVAL_; /* This is the only auxiliary chord on this keypad. */
        char path[sizeof local_aux[0]];
        int rc=copy_string_from_user(current,(uintptr_t)b.path,path,sizeof path);
        if(rc<0)return rc;
        if(*path && (strncmp(path,"/bin/",5) || !bin_name_valid(path+5)))return -EINVAL_;
        strcpy(local_aux[vt-1],path);
        return 0;
    }
    case TIOCGOPENLINE: {
        if (t->pty) return t->pty->line_open;
        if (!tty_vt_number(current->tty)) return -25;
        unsigned len = t->job_live ? t->job_len : t->out_len;
        const char *text = t->job_live ? t->job_out : t->out;
        return len && text[len-1] != '\n' && text[len-1] != '\r';
    }
    case TIOCADDHISTORY: {
        if (!tty_vt_number(current->tty) || !current->is_shell || current->ppid)
            return -EPERM_;
        char text[LINE];
        int rc=copy_string_from_user(current,va,text,sizeof text);
        return rc<0 ? rc : console_history_add(current->tty,text);
    }
    case TIOCSETLOCALPROMPT: {
        if (!tty_vt_number(current->tty) || !current->is_shell || current->ppid)
            return -EPERM_;
        struct local_prompt prompt;
        if (copy_from_user(current, va, &prompt, sizeof prompt)) return -EFAULT_;
        if (!memchr(prompt.directory, 0, sizeof prompt.directory) || prompt.error_marker > 1)
            return -EINVAL_;
        if (current->tty == TTY_LOCAL) console_boot_handoff();
        return console_set_prompt(current->tty, &prompt);
    }
    case TIOCENTERALT: {
        if (!t->pty) return -25;
        if (current->background) return -EBUSY_;
        if (current->pgid != p->foreground) {
            /* A child can run between spawn and its shell's foreground wait.
             * Wait for that handoff rather than switching to batch mode. */
            struct proc *leader = proc_by_pid(current->pgid);
            if (p->foreground == p->session &&
                (current->ppid == p->session || (leader && leader->ppid == p->session)))
                return -EAGAIN_;
            return -EBUSY_;
        }
        return pty_enter_alt(p, current->pid, va);
    }
    case TIOCLEAVEALT:
        if (!t->pty) return -25;
        if (p->alt_owner == current->pid) current->sleeping = 0;
        pty_leave_alt(p, current->pid);
        return 0;
    case TIOCALTWAIT: {
        /* The frame deadline belongs to the alternate screen. Only an
         * outstanding wait may arm a scheduler wakeup. A key completes the
         * syscall even if the app writes before the frame deadline. */
        current->sleeping = 0;
        if (!t->pty || p->alt_owner != current->pid || p->foreground != current->pgid)
            return -EINTR_;
        if (va > 0x7fffffffu) return -EINVAL_;
        if (!p->alt_timed) {
            p->alt_deadline = uptime_ms + va;
            p->alt_timed = 1;
        }
        if ((int32_t)(uptime_ms - p->alt_deadline) >= 0) {
            p->alt_timed = 0;
            return 0;
        }
        unsigned char key;
        if (pty_slave_read(p, &key, 1) == 1) return (int)key + 1;
        current->wake_ms = p->alt_deadline;
        current->sleeping = 1;
        return -EAGAIN_;
    }
    case TIOCGPGRP: return copy_to_user(current, va, &p->foreground, sizeof(int));
    case TIOCSPGRP: {
        int group;
        if (copy_from_user(current, va, &group, sizeof group)) return -EFAULT_;
        if (group <= 0) return -EINVAL_;
        struct proc *q;
        for (q = procs; q; q = q->next)
            if (q->pgid == group && q->tty == current->tty && q->state != PROC_ZOMBIE) break;
        if (!q) return -EPERM_;
        if (current->pgid != p->foreground &&
            current->sig_handler[22] != 1 && !(current->sig_mask & (1u << 22))) {
            signal_group(current->tty, current->pgid, 22);
            return -EINTR_;
        }
        p->foreground = group;
        return 0;
    }
    case TIOCGWINSZ: return copy_to_user(current, va, &p->size, sizeof size);
    case TIOCSWINSZ:
        if (copy_from_user(current, va, &size, sizeof size)) return -EFAULT_;
        if (!size.ws_col || !size.ws_row) return -EINVAL_;
        p->size = size;
        signal_group(current->tty, p->foreground, SIGWINCH);
        return 0;
    case TCGETS: return copy_to_user(current, va, &p->attr, sizeof attr);
    case TCSETS: case TCSETSW: case TCSETSF:
        if (copy_from_user(current, va, &attr, sizeof attr)) return -EFAULT_;
        if (attr.c_cc[VTIME] || (attr.c_iflag & ~ICRNL) ||
            (attr.c_oflag & ~(OPOST | ONLCR)) ||
            (attr.c_lflag & ~(ICANON | ISIG | ECHO))) return -EINVAL_;
        if (op != TCSETS && p->used) return -EAGAIN_;
        if (op == TCSETSF) p->ready = p->edit = 0;
        if (!(attr.c_lflag & ICANON)) {
            p->ready += p->edit;
            p->edit = 0;
        }
        p->attr = attr;
        return 0;
    default: return -25;
    }
}

/* A FAT open can descend through directory creation and allocation. Keep
 * its call chain free of buffers from unrelated read/write/ioctl operations. */
__attribute__((noinline)) static void handle_open_syscall(struct trapframe *tf)
{
    char path[PROC_PATH];
    int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
    if (!rc) rc = fd_open(current, path, (int)tf->r[1]);
    tf->r[0] = (uint32_t)rc;
}

__attribute__((noinline)) static void handle_io_syscall(struct trapframe *tf)
{
    uint32_t num = tf->r[7];
    switch (num) {
    case SYS_WRITE: {
        int fd = (int)tf->r[0];
        uint32_t buf = tf->r[1], len = tf->r[2];
        if (len && !user_range_ok(current, buf, len, 0)) {
            tf->r[0] = (uint32_t)-EFAULT_;
            break;
        }
        unsigned type = (unsigned)fd < MAX_FDS ? current->fds[fd].type : FD_NONE;
        unsigned sent = current->tty_written;
        long rc = fd_write(current, fd, (const void *)(uintptr_t)(buf + sent), len - sent);
        if (type == FD_CONSOLE) {
            if (rc > 0) sent += rc;
            if (rc >= 0 && sent < len) {
                current->tty_written = sent;
                capture_sliced_child(current);
                block_current();
                return;
            }
            current->tty_written = 0;
            if (sent) rc = sent;
        }
        /* PCM is a nonblocking stream: a full sample queue must not
           suspend input/rendering while the DAC finishes an older block. */
        if (rc == -EAGAIN_ && type != FD_PTM && type != FD_UINPUT && type != FD_AUDIO) {
            block_current();
            return;
        }
        if (type == FD_PIPE && rc == -EPIPE_) proc_kill(current->pid, SIGPIPE);
        if (type == FD_PIPE && rc >= 0)
            proc_wake_blocked();
        tf->r[0] = (uint32_t)(int)rc;
        break;
    }
    case SYS_READCMD:
    case SYS_READ: {
        int fd = (int)tf->r[0];
        uint32_t buf = tf->r[1], len = tf->r[2];
        if (len && !user_range_ok(current, buf, len, 1)) {
            tf->r[0] = (uint32_t)-EFAULT_;
            break;
        }
        int is_pipe = fd >= 0 && fd < MAX_FDS && current->fds[fd].type == FD_PIPE;
        if (len && fd >= 0 && fd < MAX_FDS && current->tty == TTY_LOCAL &&
            current->fds[fd].type == FD_CONSOLE) console_boot_handoff();
        long rc = fd_read(current, fd, (void *)(uintptr_t)buf, len);
        if (current->state == PROC_STOPPED) return;
        if (rc == -EAGAIN_ && fd>=0 && fd<MAX_FDS && current->fds[fd].type != FD_PTM && current->fds[fd].type != FD_AUDIOIN && current->fds[fd].type != FD_RADIO && current->fds[fd].type != FD_VIDEO) {
            if (current->fds[fd].type == FD_INPUT) capture_sliced_child(current);
            block_current();
            return;
        }
        if (is_pipe && rc >= 0)
            proc_wake_blocked();
        tf->r[0] = (uint32_t)(int)rc;
        break;
    }
    case SYS_IOCTL: {
        unsigned fd = tf->r[0], op = tf->r[1], arg = tf->r[2];
        if(fd<MAX_FDS && current->fds[fd].type==FD_WLOST) { tf->r[0]=-EPIPE_; break; }
        if(fd<MAX_FDS && current->fds[fd].type==FD_UINPUT) {
            int rc=-ENOTTY_;
            if(!tty_device_access(current))rc=-EACCES_;
            else if(op==UINPUTIO_TEXT_TARGET){
                struct uinput_target target;
                rc=console_virtual_text_target(&target);
                if(!rc&&copy_to_user(current,arg,&target,sizeof target))rc=-EFAULT_;
            }else if(op==UINPUTIO_ACTIVITY){
                rc=arg ? -EINVAL_ : (display_idle_activity(), 0);
            }else if(op==UINPUTIO_TEXT){
                struct uinput_text text;
                rc=copy_from_user(current,arg,&text,sizeof text)?-EFAULT_:console_virtual_text(&text);
            }
            tf->r[0]=rc;break;
        }
        if(fd<MAX_FDS && current->fds[fd].type==FD_WM) {
            int rc=wm_control(current,op,arg);
            if(op==WMIO_WAIT && rc==-EAGAIN_){ block_current(); return; }
            tf->r[0]=rc; break;
        }
        if(fd<MAX_FDS && current->fds[fd].type==FD_WINPUT && op==INPUTIO_ROUTING) {
            tf->r[0]=wm_set_routes(current->pid,arg); break;
        }
        if (fd < MAX_FDS && current->fds[fd].type == FD_PTM) {
            int rc = ptm_ioctl(current, fd, op, arg);
            if (op == PTM_WAIT && rc == -EAGAIN_) { block_current(); return; }
            tf->r[0] = rc;
            break;
        }
        if (fd < MAX_FDS && op == INPUTIO_ROUTING && current->fds[fd].type == FD_INPUT) {
            tf->r[0]=input_set_routes(current->pid,arg);
            break;
        }
        if (fd < MAX_FDS && op == OVERLAYIO_GET_OWNER && current->fds[fd].type == FD_OVERLAY) {
            if ((current->fds[fd].flags & O_ACCMODE) != O_RDONLY)
                tf->r[0] = -EBADF_;
            else if (arg)
                tf->r[0] = -EINVAL_;
            else if (!tty_device_access(current))
                tf->r[0] = -EACCES_;
            else
                tf->r[0] = overlay_get_owner();
            break;
        }
#ifdef PIOS_PAN
        if(fd<MAX_FDS && current->fds[fd].type==FD_VIDEO){
            int rc;
            if(!tty_local_control(current))rc=-EACCES_;
            else if(op==VIDEOIO_GET){
                struct pios_video_info info={0};
                rc=video_control(current->pid,op,0,&info);
                if(!rc&&copy_to_user(current,arg,&info,sizeof info))rc=-EFAULT_;
            }else if(op==VIDEOIO_PREVIEW){
                struct pios_video_preview q;
                rc=copy_from_user(current,arg,&q,sizeof q)?-EFAULT_:0;
                if(!rc&&(!q.pixels||(q.pixels&1u)||q.bytes!=40960u||q.rotation>3u||
                         !((q.width==160u&&q.height==128u)||(q.width==128u&&q.height==160u))))rc=-EINVAL_;
                if(!rc&&!user_range_ok(current,q.pixels,q.bytes,1))rc=-EFAULT_;
                if(!rc)rc=video_preview(current->pid,&q);
            }else if(op==VIDEOIO_STATS){
                struct pios_video_stats stats={0};
                rc=video_stats(current->pid,&stats);
                if(!rc&&copy_to_user(current,arg,&stats,sizeof stats))rc=-EFAULT_;
            }else rc=video_control(current->pid,op,arg,NULL);
            tf->r[0]=rc;break;
        }
        if(fd<MAX_FDS && current->fds[fd].type==FD_RADIO){
            if(op==RADIO_STREAM){
                struct radio_stream stream={0};
                int rc=!tty_local_control(current)?-EACCES_:
                       radio_stream_status(current->pid,&stream);
                if(rc>=0 && copy_to_user(current,arg,&stream,sizeof stream))rc=-EFAULT_;
                tf->r[0]=rc;break;
            }
            struct fm_sample sample={0};
            int rc=!tty_local_control(current)?-EACCES_:
                   radio_command(current->pid,op,arg,&sample);
            if(rc>=0 && op==RADIO_STATUS && copy_to_user(current,arg,&sample,sizeof sample))
                rc=-EFAULT_;
            tf->r[0]=rc;break;
        }
        if(fd<MAX_FDS && current->fds[fd].type==FD_AUDIOIN){
            int rc=!tty_local_control(current)?-EACCES_:
                   op==MICIO_SET_LANE?mic_set_lane(current->pid,arg):
                   op==AUDIOIO_SET_RATE?mic_set_rate(current->pid,arg):
                   op==AUDIOIO_SET_CHANNELS?mic_set_channels(current->pid,arg):-EINVAL_;
            tf->r[0]=rc;break;
        }
        if(fd<MAX_FDS && current->fds[fd].type==FD_AUDIO){
            int rc=op==AUDIOIO_SET_RATE?audio_set_rate(current->pid,arg):
                   op==AUDIOIO_SET_CHANNELS?audio_set_channels(current->pid,arg):-EINVAL_;
            tf->r[0]=rc;break;
        }
#endif
        if (fd < MAX_FDS && op == INPUTIO_POLL && (current->fds[fd].type == FD_INPUT || current->fds[fd].type == FD_WINPUT)) {
            /* input_key(), input_read() and wm_read() stamp events with
             * scheduler uptime. The hardware CPU accounting timer starts
             * before the scheduler, so it is a different clock epoch. */
            struct input_poll poll = {.now_ms = uptime_ms};
            if (!user_range_ok(current, arg, sizeof poll, 1)) {
                tf->r[0] = -EFAULT_;
                break;
            }
            int rc = current->fds[fd].type==FD_WINPUT ? wm_read(current->pid,&poll.event,sizeof poll.event) :
                                                        input_read(&poll.event, sizeof poll.event);
            if (rc == -EAGAIN_) rc = 0;
            else if (rc == sizeof poll.event) rc = 1;
            if (rc >= 0 && copy_to_user(current, arg, &poll, sizeof poll)) rc = -EFAULT_;
            tf->r[0] = rc;
            break;
        }
        if (fd < MAX_FDS && (op == FBIO_SET_GEOMETRY || op == FBIO_GET_GEOMETRY) &&
            (current->fds[fd].type == FD_FB || current->fds[fd].type == FD_WFB)) {
            int window=current->fds[fd].type==FD_WFB;
            if(op==FBIO_GET_GEOMETRY)
                tf->r[0]=arg ? -EINVAL_ : window ? wm_get_geometry(current->pid) : (int)fb_get_geometry();
            else
                tf->r[0]=window ? wm_set_geometry(current->pid,arg) : fb_set_geometry(arg);
            break;
        }
        if (fd < MAX_FDS && (op == FBIO_KEEP_AWAKE_SET || op == FBIO_KEEP_AWAKE_GET) &&
            (current->fds[fd].type == FD_FB || current->fds[fd].type == FD_WFB)) {
            int window=current->fds[fd].type==FD_WFB;
            if(op==FBIO_KEEP_AWAKE_GET)
                tf->r[0]=arg ? -EINVAL_ : window ? wm_keep_awake_get(current->pid) : (int)fb_keep_awake_get();
            else
                tf->r[0]=window ? wm_keep_awake_set(current->pid,arg) : fb_keep_awake_set(arg);
            break;
        }
        if (fd < MAX_FDS && op == FBIO_WAIT_WRITABLE && (current->fds[fd].type == FD_FB || current->fds[fd].type == FD_WFB)) {
            int ready = (current->fds[fd].type==FD_WFB ? wm_writable(current->pid) : fb_writable()) ? FB_READY_WRITE : 0;
            if ((arg & FB_WAIT_INPUT) && process_input_pending(current->pid))
                ready |= FB_READY_INPUT;
            uint32_t timeout = arg & ~FB_WAIT_INPUT;
            if (ready || !timeout) {
                current->sleeping = 0;
                tf->r[0] = ready ? ready : -EAGAIN_;
                break;
            }
            /* Recheck the condition and keep the original deadline on any
             * unrelated wake. Scheduler and framebuffer state share one CPU. */
            if (!current->sleeping) {
                current->wake_ms = uptime_ms + timeout;
                current->sleeping = 1;
            }
            if ((int32_t)(uptime_ms - current->wake_ms) >= 0) {
                current->sleeping = 0;
                tf->r[0] = -ETIMEDOUT_;
                break;
            }
            block_current();
            return;
        }
        if (fd < MAX_FDS && op == FBIO_IMMEDIATE && (current->fds[fd].type == FD_FB || current->fds[fd].type == FD_WFB)) {
            if (arg>1) tf->r[0]=-EINVAL_;
            else if (current->fds[fd].type==FD_WFB) tf->r[0]=wm_set_immediate(current->pid,arg);
            else { fb_set_immediate(arg); tf->r[0]=0; }
            break;
        }
        int rc = terminal_ioctl(fd, op, arg);
        if (rc == -EAGAIN_) { block_current(); return; }
        tf->r[0] = rc;
        break;
    }
    case SYS_ISATTY:
        tf->r[0] = tf->r[0] < MAX_FDS && current->fds[tf->r[0]].type == FD_CONSOLE;
        break;
    case SYS_DUP:
        tf->r[0] = fd_dup(current, tf->r[0], tf->r[1]);
        break;
    case SYS_READDIR: {
        struct pios_dirent entry;
        if (!user_range_ok(current,tf->r[1],sizeof entry,1)) { tf->r[0]=-EFAULT_; break; }
        int rc=fd_readdir(current,(int)tf->r[0],&entry);
        if (rc>0 && copy_to_user(current,tf->r[1],&entry,sizeof entry))rc=-EFAULT_;
        tf->r[0]=rc;break;
    }
    case SYS_FCNTL:
        tf->r[0]=fd_fcntl(current,(int)tf->r[0],tf->r[1],tf->r[2]);
        break;
    case SYS_STAT:
    case SYS_ACCESS: {
        char path[PROC_PATH]; struct pios_stat st;
        int rc=copy_string_from_user(current,tf->r[0],path,sizeof path);
        if (!rc) {
            if (num==SYS_ACCESS) rc=fd_access(current,path,tf->r[1]);
            else {
                rc=fd_stat(current,path,&st);
                if (!rc && copy_to_user(current,tf->r[1],&st,sizeof st))rc=-EFAULT_;
            }
        }
        tf->r[0]=rc;break;
    }
    case SYS_FSTAT: {
        struct pios_stat st;
        int rc=fd_fstat(current,(int)tf->r[0],&st);
        if (!rc && copy_to_user(current,tf->r[1],&st,sizeof st))rc=-EFAULT_;
        tf->r[0]=rc;break;
    }
    case SYS_FSYNC:
        tf->r[0]=(uint32_t)fd_fsync(current,(int)tf->r[0]);break;
    case SYS_FTRUNCATE:
        tf->r[0]=(uint32_t)fd_ftruncate(current,(int)tf->r[0],(int32_t)tf->r[1]);break;
    case SYS_RENAME_NOREPLACE: {
        char src[PROC_PATH], dst[PROC_PATH];
        int rc=copy_string_from_user(current,tf->r[0],src,sizeof src);
        if(!rc)rc=copy_string_from_user(current,tf->r[1],dst,sizeof dst);
        if(!rc)rc=vfs_rename_noreplace(current,src,dst);
        tf->r[0]=(uint32_t)rc;break;
    }
    case SYS_CLOSE:
        tf->r[0] = (uint32_t)fd_close(current, (int)tf->r[0]);
        proc_wake_blocked();
        break;
    case SYS_FDTYPE: {
        unsigned type=tf->r[0] < MAX_FDS ? current->fds[tf->r[0]].type : FD_NONE;
        tf->r[0]=type==FD_WFB?FD_FB:type==FD_WINPUT?FD_INPUT:type;
        break;
    }
    case SYS_PIPE2:
    case SYS_PIPE: {
        uint32_t out_va = tf->r[0];
        int fds[2];
        int rc = fd_pipe(current, fds);
        if (!rc && num == SYS_PIPE2) {
            current->fds[fds[0]].flags |= FD_CLOEXEC;
            current->fds[fds[1]].flags |= FD_CLOEXEC;
        }
        if (!rc && copy_to_user(current, out_va, fds, sizeof fds)) {
            fd_close(current, fds[0]);
            fd_close(current, fds[1]);
            rc = -EFAULT_;
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_CHDIR: {
        char path[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
        if (!rc)
            rc = vfs_chdir(current, path);
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_GETCWD: {
        const char *cwd = current->cwd[0] ? current->cwd : "/tmp";
        tf->r[0] = (uint32_t)copy_reply(current, cwd, tf->r[0], tf->r[1]);
        break;
    }
    case SYS_LSEEK:
        tf->r[0] = (uint32_t)(int)fd_lseek(current, (int)tf->r[0], (int32_t)tf->r[1],
                                           (int)tf->r[2]);
        break;
    case SYS_GETDENTS_FULL:
    case SYS_GETDENTS: {
        int fd = (int)tf->r[0], exact = num == SYS_GETDENTS_FULL;
        uint32_t va = tf->r[1], cap = tf->r[2];
        char name[FF_LFN_BUF + 1];
        if (exact && cap < sizeof name) {
            tf->r[0] = (uint32_t)-EINVAL_;
            break;
        }
        int rc = fd_getdents(current, fd, name, sizeof name, exact);
        if (rc > 0) {
            unsigned len = (unsigned)strlen(name) + 1;
            if (len > cap)
                rc = -ENAMETOOLONG_;
            else if (copy_to_user(current, va, name, len))
                rc = -EFAULT_;
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_MKDIR:
    case SYS_UNLINK:
    case SYS_RMDIR:
    case SYS_UTIME:
    case SYS_UMOUNT: {
        char path[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
        if (!rc) {
            if (num == SYS_MKDIR)
                rc = vfs_mkdir(current, path);
            else if (num == SYS_UNLINK)
                rc = vfs_unlink(current, path, 0);
            else if (num == SYS_RMDIR)
                rc = vfs_unlink(current, path, 1);
            else if (num == SYS_UTIME)
                rc = vfs_utime(current, path);
            else
                rc = vfs_umount(path);
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_MOVE: {
        char src[PROC_PATH], dst[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], src, sizeof src);
        if (!rc)
            rc = copy_string_from_user(current, tf->r[1], dst, sizeof dst);
        if (!rc)
            rc = vfs_move(current, src, dst, (int)tf->r[2]);
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_MOUNT: {
        char path[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
        if (!rc) {
            if (!path[0]) {
                char out[MSG];
                mount_status(out);
                rc = copy_reply(current, out, tf->r[1], tf->r[2]);
            } else {
                rc = vfs_mount_path(current, path);
            }
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_FSTAB:
        tf->r[0] = tf->r[0] <= 1 ? (uint32_t)fstab_apply((int)tf->r[0]) : (uint32_t)-EINVAL_;
        break;
    case SYS_FSLOG:
        fs_log(tf->r[0], (int)tf->r[1]);
        tf->r[0] = 0;
        break;
    default:
        tf->r[0] = (uint32_t)-ENOSYS_;
        break;
    }
}

__attribute__((noinline)) static void handle_process_syscall(struct trapframe *tf)
{
    uint32_t num = tf->r[7];
    switch (num) {
    case SYS_EXIT:
        proc_terminate(current, (int)tf->r[0]);
        break;
    case SYS_YIELD:
        current->state = PROC_READY;
        break;
    case SYS_ALLOC_PAGE: {
        if (page_free_count()<=SWAP_RESERVE_PAGES && swap_busy()) {
            block_current();
            return;
        }
        /* Anonymous, zero-filled process page. Fork, swap, exec and exit
         * use the same page table and lifetime as writable ELF pages. */
        tf->r[0] = (uint32_t)-ENOMEM_;
        unsigned i = current->n_pages;
        /* Anonymous mappings live until exec/exit. Do not rescan the
         * allocated prefix for each page. Swapped mappings stay reserved. */
        uint32_t begin = current->anon_next ? current->anon_next : USER_BASE + PAGE_SIZE;
        for (uint32_t va = begin; va < USER_BASE + USER_SPAN; va += PAGE_SIZE) {
            unsigned j = 0;
            while (j < i && current->user_pages[j].va != va) j++;
            if (j != i) continue;
            uintptr_t pa = proc_take_frame(current, KEEP_RESERVE, MEM_USER);
            /* A low watermark alone is not a global OOM. An explicit
             * allocation can still return ENOMEM without killing a peer. */
            if (!pa && !page_free_count() && oom_kill(SWAP_RESERVE_PAGES + 1)) {
                if (current->state == PROC_ZOMBIE) return;
                pa = proc_take_frame(current, KEEP_RESERVE, MEM_USER);
            }
            if (!pa) break;
            if (!user_pages_reserve(&current->user_pages, &current->page_capacity, i + 1) ||
                mmu_map_user(current->l2_table, va, pa, 1) < 0) {
                page_free(pa);
                break;
            }
            current->user_pages[i].pa = pa;
            current->user_pages[i].va = va;
            current->user_pages[i].prot = 1;
            current->user_pages[i].refault=0;
            current->user_pages[i].file_ref=0;
            current->n_pages++;
            current->anon_next = va + PAGE_SIZE;
            arch_mmu_flush();
            tf->r[0] = va;
            break;
        }
        break;
    }
    case SYS_FORK:
        tf->r[0] = (uint32_t)proc_fork_current(current);
        break;
    case SYS_GETPID:
        tf->r[0] = (uint32_t)current->pid;
        break;
    case SYS_SLEEP_MS:
        if (!current->sleeping) {
            if (tf->r[0] > 0x7fffffff) { tf->r[0] = -EINVAL_; break; }
            current->wake_ms = uptime_ms + tf->r[0];
            current->sleeping = 1;
        }
        if ((int32_t)(uptime_ms - current->wake_ms) < 0) { block_current(); return; }
        current->sleeping = tf->r[0] = 0;
        break;
    case SYS_JOBCTL:
        tf->r[0] = job_control(tf->r[0], tf->r[1], tf->r[2]);
        break;
    case SYS_SPAWNVE_ATTR:
    case SYS_SPAWNVE:
    case SYS_SPAWN: {
        char path[PROC_PATH];
        struct spawn_attr attr = {(const char *)(uintptr_t)tf->r[0],tf->r[1],
                                  (char *const *)(uintptr_t)tf->r[2], (char *const *)(uintptr_t)tf->r[3],0};
        int rc = num == SYS_SPAWNVE_ATTR ? copy_from_user(current, tf->r[0], &attr, sizeof attr) : 0;
        if (!rc && (attr.flags & ~(SPAWN_NEW_PGROUP | SPAWN_RESTRICTED))) rc = -EINVAL_;
        if (!rc) rc = copy_string_from_user(current, (uintptr_t)attr.path, path, sizeof path);
        if (!rc)
            rc = prepare_args(base_name(path), attr.argc, (uintptr_t)attr.argv);
        if (!rc) rc = num==SYS_SPAWN
            ? pios_account_environment(current->cred.uid,startup_account_pair)
            : prepare_env((uintptr_t)attr.envp); /* Explicit envp, even empty, wins. */
        if (!rc)
            rc = spawn_elf_path(current->cwd, path, 2, current->tty, current->pid, current, &startup);
        /* The process cannot run between creation and group assignment. */
        if (rc > 0 && attr.flags) {
            struct proc *child = proc_by_pid(rc);
            if (attr.flags & SPAWN_NEW_PGROUP) child->pgid = rc;
            if (attr.flags & SPAWN_RESTRICTED) {
                child->restricted = 1;
                for (int i = 3; i < MAX_FDS; ++i)
                    if (child->fds[i].type) fd_close(child, i);
            }
        }
        reset_startup();
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_TIMES: {
        charge_cpu(cpu_now());
        struct pios_times times = {
            current->cpu_ms - current->cpu_system_ms, current->cpu_system_ms,
            current->children_user_ms,current->children_system_ms
        };
        if (tf->r[0] && copy_to_user(current, tf->r[0], &times, sizeof times)) tf->r[0]=-EFAULT_;
        else tf->r[0]=uptime_ms;
        break;
    }
    case SYS_GETPPID:
        tf->r[0] = current->ppid;
        break;
    case SYS_SETPGID:
        tf->r[0] = (uint32_t)set_process_group(current, (int)tf->r[0], (int)tf->r[1]);
        break;
    case SYS_WAITPOSIX: {
        current->waiting_pid = 0;
        int rc = wait_posix(current, (int)tf->r[0], tf->r[1], tf->r[2]);
        if (rc == -EAGAIN_) { block_current(); return; }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_WAITPID:
    case SYS_WAIT: {
        current->waiting_pid = 0;
        unsigned opts = num == SYS_WAITPID ? tf->r[2] : 0;
        int pid = (int)tf->r[0];
        int rc = num == SYS_WAITPID && ((opts & ~WAIT_NOHANG) || (!pid || pid < -1)) ?
                 -EINVAL_ : wait_user(current, pid, tf->r[1], opts, num == SYS_WAITPID);
        if (rc == -EAGAIN_) {
            block_current();
            struct ttybuf *t = find_tty(current->tty);
            struct pty *local = find_keypad(current->tty);
            if (current->is_shell && local) {
                struct proc *child = proc_by_pid(current->waiting_pid);
                if (child && !child->background) local->foreground = child->pgid;
            }
            if (current->is_shell && t && t->pty) {
                struct proc *child = proc_by_pid(current->waiting_pid);
                if (child && !child->background) {
                    t->pty->foreground = child->pgid;
                    for (struct proc *q = procs; q; q = q->next)
                        if (q->tty == child->tty && q->pgid == child->pgid &&
                            q->state == PROC_BLOCKED && q->blocked &&
                            q->tf->r[7] == SYS_IOCTL && q->tf->r[1] == TIOCENTERALT)
                            q->state = PROC_READY;
                }
            }
            if (current->is_shell && t && t->job_live && !t->foreground_pgid) {
                t->job_pid = current->waiting_pid;
                t->foreground_pgid = current->waiting_pid;
            }
            capture_waiting_child(current);
            return;
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_EXECVE:
    case SYS_EXEC: {
        char path[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
        if (!rc)
            rc = prepare_args(base_name(path), tf->r[1], tf->r[2]);
        if (!rc && (num == SYS_SPAWNVE || num == SYS_EXECVE))
            rc = prepare_env(tf->r[3]);
        if (!rc) {
            rc = exec_elf_path(current, path);
            if (!rc) { reset_startup(); break; }
        }
        reset_startup();
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_SIGMASK: {
        uint32_t old = current->sig_mask, set;
        int rc = 0;
        if (tf->r[1] && copy_from_user(current, tf->r[1], &set, sizeof set)) rc = -EFAULT_;
        if (!rc && tf->r[2] && copy_to_user(current, tf->r[2], &old, sizeof old)) rc = -EFAULT_;
        if (!rc && tf->r[1]) {
            if (tf->r[0] == PIOS_SIG_SETMASK) current->sig_mask = mask_valid(set);
            else if (tf->r[0] == PIOS_SIG_BLOCK) current->sig_mask = mask_valid(old | set);
            else if (tf->r[0] == PIOS_SIG_UNBLOCK) current->sig_mask = old & ~set;
            else rc = -EINVAL_;
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_SIGACTION_POSIX: {
        int sig = (int)tf->r[0], rc = 0;
        if (sig <= 0 || sig >= NSIG) { tf->r[0] = -EINVAL_; break; }
        struct pios_sigaction act, old = {
            current->sig_handler[sig], current->sig_restorer[sig],
            current->sig_action_mask[sig], current->sig_action_flags[sig]
        };
        if (tf->r[1]) {
            if (sig == SIGKILL || sig == SIGSTOP) rc = -EINVAL_;
            else if (copy_from_user(current, tf->r[1], &act, sizeof act)) rc = -EFAULT_;
            else if (act.flags & ~(PIOS_SA_NOCLDSTOP|PIOS_SA_NODEFER|PIOS_SA_RESETHAND)) rc = -EINVAL_;
            else if (act.handler > 1 && (!user_range_ok(current, act.handler & ~1u, 2, 0) ||
                     !user_range_ok(current, act.restorer & ~1u, 2, 0))) rc = -EFAULT_;
        }
        if (!rc && tf->r[2] && copy_to_user(current, tf->r[2], &old, sizeof old)) rc = -EFAULT_;
        if (!rc && tf->r[1]) {
            current->sig_handler[sig] = act.handler;
            current->sig_restorer[sig] = act.restorer;
            current->sig_action_mask[sig] = mask_valid(act.mask);
            current->sig_action_flags[sig] = act.flags;
            if (act.handler == 1) current->sig_pending &= ~(1u << sig);
        }
        tf->r[0] = rc;
        break;
    }
    case SYS_SIGSUSPEND: {
        uint32_t set;
        if (!current->sig_suspended) {
            if (copy_from_user(current, tf->r[0], &set, sizeof set)) { tf->r[0] = -EFAULT_; break; }
            current->suspend_mask = current->sig_mask;
            current->sig_mask = mask_valid(set);
            current->sig_suspended = 1;
        }
        if (!caught_signals(current)) { block_current(); return; }
        tf->r[0] = -EINTR_;
        break;
    }
    case SYS_KILL_POSIX: {
        int pid = (int)tf->r[0], sig = (int)tf->r[1], rc = -ESRCH_;
        if (sig < 0 || sig >= NSIG || pid == INT32_MIN) { tf->r[0] = -EINVAL_; break; }
        for (struct proc *p = procs; p; p = p->next) {
            if (p->state == PROC_ZOMBIE || (pid > 0 && p->pid != pid) ||
                (pid == 0 && p->pgid != current->pgid) || (pid < -1 && p->pgid != -pid) ||
                (pid == -1 && p == current)) continue;
            if (current->cred.uid && current->cred.uid != p->cred.uid) {
                if (rc == -ESRCH_) rc = -EPERM_;
                continue;
            }
            rc = sig ? proc_kill(p->pid, sig) : 0;
        }
        tf->r[0] = rc;
        break;
    }
    case SYS_KILL: {
        struct proc *target = proc_by_pid((int)tf->r[0]);
        if (target && current->cred.uid && current->cred.uid != target->cred.uid)
            tf->r[0] = -EPERM_;
        else tf->r[0] = (uint32_t)proc_kill((int)tf->r[0], (int)tf->r[1]);
        break;
    }
    case SYS_SIGACTION: {
        int sig = (int)tf->r[0];
        uint32_t handler = tf->r[1], restorer = tf->r[2];
        if (sig <= 0 || sig >= NSIG || sig == SIGKILL || sig == SIGSTOP) {
            tf->r[0] = (uint32_t)-EINVAL_;
            break;
        }
        if (handler > 1 && (!user_range_ok(current, handler & ~1u, 2, 0) ||
                        !user_range_ok(current, restorer & ~1u, 2, 0))) {
            tf->r[0] = (uint32_t)-EFAULT_;
            break;
        }
        current->sig_handler[sig] = handler;
        current->sig_restorer[sig] = restorer;
        current->sig_action_mask[sig] = current->sig_action_flags[sig] = 0;
        tf->r[0] = 0;
        break;
    }
    case SYS_SIGRETURN: {
        uint32_t sp = tf->sp_usr;
        struct sigframe frame;
        if (copy_from_user(current, sp, &frame, sizeof frame)) {
            current->term_sig = SIGSEGV;
            proc_terminate(current, 128 + SIGSEGV);
            break;
        }
        frame.tf.cpsr = (frame.tf.cpsr & 0xf0000020u) | 0x10u;
        current->sig_mask = mask_valid(frame.mask);
        memcpy(tf, &frame.tf, sizeof *tf);
        break;
    }
    case SYS_GETPGRP:
        tf->r[0] = current->pgid;
        break;
    default:
        tf->r[0] = (uint32_t)-ENOSYS_;
        break;
    }
}

__attribute__((noinline)) static void handle_package_syscall(struct trapframe *tf)
{
    uint32_t num = tf->r[7];
    switch (num) {
    case SYS_PKG: {
        char name[BIN_NAME + 1], out[MSG];
        int rc = copy_string_from_user(current, tf->r[1], name, sizeof name);
        if (!rc && tf->r[3] < MSG) rc = -ENOSPC_;
        if (!rc && !user_range_ok(current, tf->r[2], MSG, 1)) rc = -EFAULT_;
        if (!rc) {
            rc = bin_manage(tf->r[0], name, out);
            if (tf->r[0] == 1) klog("pkg", "remove", rc ? errno_text(rc) : name);
        }
        if (!rc) rc = copy_reply(current, out, tf->r[2], tf->r[3]);
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_TMP_SD:
        tf->r[0]=(uint32_t)tmp_mount_sd();
        break;
    default:
        tf->r[0] = (uint32_t)-ENOSYS_;
        break;
    }
}

__attribute__((noinline)) static void handle_other_syscall(struct trapframe *tf)
{
    uint32_t num = tf->r[7];
    switch (num) {
#ifdef PIOS_PAN
    case SYS_AUDIO_CONTROL: {
        unsigned op=tf->r[0];
        int rc;
        if (op>=0x4120u && op<=0x412fu) {
            if (op==MICIO_GET) {
                struct pios_mic_info state;
                if (tf->r[2]!=sizeof state) rc=-EINVAL_;
                else if (!user_range_ok(current,tf->r[1],sizeof state,1)) rc=-EFAULT_;
                else {
                    rc=mic_control(op,0,&state);
                    if (!rc && copy_to_user(current,tf->r[1],&state,sizeof state)) rc=-EFAULT_;
                }
            } else if (!tty_local_control(current)) rc=-EACCES_;
            else if (tf->r[2]) rc=-EINVAL_;
            else rc=mic_control(op,tf->r[1],NULL);
        } else rc=audio_control(op,tf->r[1],tf->r[2]);
        tf->r[0]=(uint32_t)rc;
        break;
    }
#endif
#ifdef __arm__
    case SYS_BATTERY: {
        unsigned op=tf->r[0];
        int rc;
        if (op==BAT_GET) {
            struct battery_info info;
            if (tf->r[2]!=sizeof info) rc=-EINVAL_;
            else if (!user_range_ok(current,tf->r[1],sizeof info,1)) rc=-EFAULT_;
            else {
                rc=battery_control(op,&info);
                if (!rc && copy_to_user(current,tf->r[1],&info,sizeof info)) rc=-EFAULT_;
            }
        } else if (!tty_local_control(current)) rc=-EACCES_;
        else if (tf->r[1] || tf->r[2]) rc=-EINVAL_;
        else rc=battery_control(op,NULL);
        tf->r[0]=(uint32_t)rc;
        break;
    }
#endif
    case SYS_VIBRATE:
        tf->r[0] = (uint32_t)vibrator_control(tf->r[0],tf->r[1],tf->r[2]);
        break;
    case SYS_LIGHT: {
        unsigned n = tf->r[0];
        int rc = 0;
        if (n == LIGHT_KEYPAD_READ || n == LIGHT_KEYPAD_WRITE ||
            n == LIGHT_KEYPAD_LEVEL_GET || n == LIGHT_KEYPAD_LEVEL_SET)
            rc = keylight_control(n, tf->r[1]);
        else if (platform == NATIVE_SIM)
            rc = -ENODEV_;
        else if (n == LIGHT_DISPLAY_READ)
            rc = (int)light;
        else if (n >= LIGHT_IDLE_DIM_READ && n <= LIGHT_IDLE_STATE_READ)
            rc = display_idle_control(n, tf->r[1], tf->r[2]);
        else if (n == LIGHT_IDLE_INHIBITOR_READ)
            rc = tf->r[1] || tf->r[2] ? -EINVAL_ : display_idle_inhibitor();
        else if (n == LIGHT_DISPLAY_PULSE)
            rc = display_backlight_pulse(tf->r[1], tf->r[2]);
        else if (!n || n > 100)
            rc = -EINVAL_;
        else
            display_backlight_set(n);
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_TASK: {
        char name[PROC_NAME];
        int rc = copy_string_from_user(current, tf->r[1], name, sizeof name);
        if (!rc)
            rc = task_service(tf->r[0], name);
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_NET: {
        int rc = net_service(current, tf->r[0], tf->r[1], tf->r[2], tf->r[3]);
        if ((tf->r[0] == NET_OP_WAIT || tf->r[0] == NET_OP_PKG_WATCH) && rc == -EAGAIN_) {
            block_current();
            return;
        }
        current->waiting_ticket[0] = 0;
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_SERVICE: {
#ifdef PIOS_PAN
        unsigned op = tf->r[0];
        char name[PROC_NAME], reply[MSG];
        if(op==SERVICE_USER_CLAIM) {
            tf->r[0]=(current->tty<0&&!current->ppid)?service_user_claim(current->pid):-EPERM_;
            break;
        }
        if(op==SERVICE_USER_PUBLISH) {
            struct service_unit_info unit;
            int rc=copy_from_user(current,tf->r[1],&unit,sizeof unit)?-EFAULT_:0;
            if(!rc&&unit.pid>0) {
                struct proc *child=proc_by_pid(unit.pid);
                if(!child||child->ppid!=current->pid)rc=-EPERM_;
            }
            tf->r[0]=rc?rc:service_user_publish(current->pid,&unit);
            break;
        }
        if(op==SERVICE_USER_NEXT) {
            struct service_unit_request req;
            int rc=user_range_ok(current,tf->r[1],sizeof req,1)?service_user_next(current->pid,&req):-EFAULT_;
            if(rc>0&&copy_to_user(current,tf->r[1],&req,sizeof req))rc=-EFAULT_;
            tf->r[0]=rc;break;
        }
        if(op==SERVICE_USER_WAIT) {
            if(current->pid!=service_user_owner()){tf->r[0]=-EPERM_;break;}
            unsigned timeout=tf->r[1];
            if(timeout>0x7fffffffu&&timeout!=UINT32_MAX){tf->r[0]=-EINVAL_;break;}
            int ready=service_user_pending();
            for(struct proc *p=procs;p&&!ready;p=p->next)
                if(p->ppid==current->pid&&p->state==PROC_ZOMBIE)ready=1;
            if(ready||!timeout){current->sleeping=0;tf->r[0]=0;break;}
            if(timeout!=UINT32_MAX) {
                if(!current->sleeping){current->wake_ms=uptime_ms+timeout;current->sleeping=1;}
                if((int32_t)(uptime_ms-current->wake_ms)>=0){current->sleeping=0;tf->r[0]=0;break;}
            }
            block_current();return;
        }
        if(op==SERVICE_USER_QUEUE) {
            struct service_unit_request req;
            int rc=copy_from_user(current,tf->r[1],&req,sizeof req)?-EFAULT_:0;
            if(!rc)rc=service_user_queue(&req,1,reply);
            if(!rc)rc=copy_reply(current,reply,tf->r[2],tf->r[3]);
            tf->r[0]=rc;break;
        }
        if(op==SERVICE_USER_RELOAD){tf->r[0]=service_user_reload();break;}
        if (op == SERVICE_LIST_ENTRY) {
            int rc = service_list_at(tf->r[1], reply);
            if (rc > 0) {
                int copy = copy_reply(current, reply, tf->r[2], tf->r[3]);
                if (copy < 0) rc = copy;
            }
            tf->r[0] = (uint32_t)rc;
            break;
        }
        int rc = copy_string_from_user(current, tf->r[1], name, sizeof name);
        if (!rc && op != SERVICE_LIST && op != SERVICE_STATUS && service_is_builtin(name) && !tty_local_control(current))
            rc = -EPERM_;
        if (!rc)
            rc = service_request(name, op, reply);
        if (!rc)
            rc = copy_reply(current, reply, tf->r[2], tf->r[3]);
        tf->r[0] = (uint32_t)rc;
#else
        tf->r[0] = (uint32_t)-ENOSYS_;
#endif
        break;
    }
#ifdef PIOS_PAN
    case SYS_CM4_SOCKET: {
        unsigned w[36], va=tf->r[0];
        int rc=copy_from_user(current,va,w,sizeof w);
        if (!rc && !user_range_ok(current,va,sizeof w,1)) rc=-EFAULT_;
        if (!rc) rc=pan_socket(current->pid,w);
        if (!rc) rc=copy_to_user(current,va,w,sizeof w);
        tf->r[0]=(uint32_t)rc;
        break;
    }
#endif
    case SYS_CLOCK: {
        unsigned op=tf->r[0], arg=tf->r[1], size=tf->r[2];
        struct pios_calendar c;
        int rc=-EINVAL_;
        if (op==PIOS_CLOCK_POLL && !size) rc=rtc_poll_set(arg);
        if (op==PIOS_CLOCK_READ && size==sizeof c) {
            rc=user_range_ok(current,arg,sizeof c,1) ? rtc_read_calendar(&c) : -EFAULT_;
            if (!rc) rc=copy_to_user(current,arg,&c,sizeof c);
        } else if (op==PIOS_CLOCK_SET && size==sizeof c) {
            rc=copy_from_user(current,arg,&c,sizeof c);
            if (!rc) rc=rtc_begin_set(&c);
        }
        tf->r[0]=(uint32_t)rc;
        break;
    }
    case SYS_BT:
        tf->r[0] = (uint32_t)bt_service(current, tf->r[0], tf->r[1], tf->r[2], tf->r[3]);
        break;
#ifdef PIOS_NOR_BOOT
    case SYS_BOOTCTL: {
        unsigned op=tf->r[0];
        if(op==BOOT_REBOOT){
            if(copy_busy() || live_busy() || shutdown_pending) tf->r[0]=-EBUSY_;
            else { shutdown_pending=2; tf->r[0]=0; }
            break;
        }
        struct boot_status info;
        int rc=live_control(op,&info);
        if(!rc && op==BOOT_STATUS && copy_to_user(current,tf->r[1],&info,sizeof info))
            rc=-EFAULT_;
        tf->r[0]=rc;
        break;
    }
#endif
    case SYS_SHUTDOWN:
#ifdef PIOS_NOR_BOOT
        if(live_busy()){ tf->r[0]=-EBUSY_; break; }
#endif
        if (copy_busy())
            tf->r[0] = (uint32_t)-EBUSY_;
        else {
            shutdown_pending = 1;
            tf->r[0] = 0;
        }
        break;
    case SYS_KLOG: {
        char arg[PROC_PATH], out[MSG];
        int rc = copy_string_from_user(current, tf->r[0], arg, sizeof arg);
        if (!rc) {
#ifdef PIOS_NOR_BOOT
            if (!strncmp(arg,"@previous:",10))
                rc=current->cred.uid ? -EPERM_ : crash_read(arg+10,out);
            else if (!strcmp(arg,"@filed"))
                snprintf(out,sizeof out,"%u",kmsg_filed());
            else
#endif
            if (arg[0] == '@') rc = log_cursor(arg, out);
            else if (!strncmp(arg, "-b", 2)) {
#ifdef PIOS_PAN
                rc = -ENOSYS_; /* Legacy custom-channel incident snapshots only. */
#else
                channel_incident(arg + 2, out);
#endif
            }
            else log_read(arg, out);
            if (!rc) rc = copy_reply(current, out, tf->r[1], tf->r[2]);
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_CPU: {
        char out[MSG];
        if (!find_tty(current->tty))
            tf->r[0] = (uint32_t)-EINVAL_;
        else {
            if (tf->r[2]) cpu_page(out, tf->r[2] - 1);
            else cpu_report(current->tty, out);
            tf->r[0] = (uint32_t)copy_reply(current, out, tf->r[0], tf->r[1]);
        }
        break;
    }
    case SYS_DISKS: {
        char out[MSG];
        unsigned mode = tf->r[2] & ~DISKS_WAIT;
        int wait = tf->r[2] & DISKS_WAIT;
        if (mode > 2 || (wait && mode == 2))
            tf->r[0] = (uint32_t)-EINVAL_;
        else {
            if (disk_report(out, mode) && wait) {
                block_current();
                return;
            }
            tf->r[0] = (uint32_t)copy_reply(current, out, tf->r[0], tf->r[1]);
        }
        break;
    }
    case SYS_PROCSTAT: {
        /* PID cursor avoids splitting rows or skipping a PID on removal. */
        struct proc *p = procs;
        while (p && (unsigned)p->pid <= tf->r[0]) p = p->next;
        if (!p) { tf->r[0] = 0; break; }
        unsigned now = cpu_now();
        charge_cpu(now);
        struct procstat row = {
            p->pid, p->ppid, p->state, p->cpu_ticks, p->cpu_ms,
            resident_pages(p) * (PAGE_SIZE / 1024), now, p->tty,
            platform == VITA_BOARD, {0}
        };
        name_copy(row.name, p->name);
        tf->r[0] = copy_to_user(current, tf->r[1], &row, sizeof row) ? -EFAULT_ : 1;
        break;
    }
    case SYS_PROCS: {
        char out[MSG];
        if (tf->r[2]) {
            proc_list_page(out, sizeof out, tf->r[2] - 1);
        } else {
            proc_list_text(out, sizeof out);
        }
        tf->r[0] = (uint32_t)copy_reply(current, out, tf->r[0], tf->r[1]);
        break;
    }
    case SYS_JOB: {
        char out[MSG];
        copy_status(out);
        tf->r[0] = (uint32_t)copy_reply(current, out, tf->r[0], tf->r[1]);
        break;
    }
    case SYS_SIM: {
        struct pios_sim_status status;
        unsigned op=tf->r[0],addr=tf->r[1],size=tf->r[2];
        int rc=-EINVAL_;
        if((op==SIM_STATUS||op==SIM_PROBE)&&size==sizeof status){
            if(!tty_device_access(current))
                rc=-EPERM_;
            else if(!user_range_ok(current,addr,size,1))
                rc=-EFAULT_;
            else{
                if(op==SIM_PROBE)sim_start();
                sim_status_read(&status);
                rc=copy_to_user(current,addr,&status,size);
            }
        }
        tf->r[0]=(uint32_t)rc;
        break;
    }
    case SYS_DISPLAY_CAPTURE: {
        unsigned address = tf->r[0];
        int rc;
        if (tf->r[1] != FB_BYTES || tf->r[2]>4)
            rc = -EINVAL_;
        else if (!tty_device_access(current))
            rc = -EPERM_;
        else if (!user_range_ok(current, address, FB_BYTES, 1))
            rc = -EFAULT_;
        else
            rc = tf->r[2] ? display_capture_native((uint8_t *)(uintptr_t)address,tf->r[2]) : display_capture((uint8_t *)(uintptr_t)address);
        tf->r[0] = rc;
        break;
    }
    case SYS_DISPLAY_MODE:
        tf->r[0] = tty_device_access(current) ? display_control(tf->r[0],tf->r[1]) : -EPERM_;
        break;
    case SYS_DISPLAY_STATS: {
        union {
            struct display_status status;
            struct display_timing timing;
            struct display_traffic traffic;
            struct display_info info;
        } state;
        unsigned op = tf->r[0], len = tf->r[2];
        int timing = op == DISPLAY_STATS_TIMING;
        int rc = -EINVAL_;
        int traffic = op == DISPLAY_STATS_TRAFFIC;
        int info=op==DISPLAY_STATS_INFO;
        if ((op == DISPLAY_STATS_STATUS || timing || traffic || info) &&
            len == (info ? sizeof state.info : traffic ? sizeof state.traffic : timing ? sizeof state.timing : sizeof state.status)) {
            if (!tty_device_access(current))
                rc = -EPERM_;
            else if (!user_range_ok(current, tf->r[1], len, 1))
                rc = -EFAULT_;
            else {
                if (info) display_info_read(&state.info);
                else if (traffic) display_traffic_read(&state.traffic);
                else if (timing) display_timing_read(&state.timing);
                else display_status_read(&state.status);
                rc = copy_to_user(current, tf->r[1], &state, len);
            }
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_RAM: {
        unsigned used, total;
        if (!ram_usage_bytes(&used, &total)) {
            tf->r[0] = (uint32_t)-ENODATA_;
        } else {
            char out[64];
            unsigned avail = (total - used) / 1024;
            snprintf(out, sizeof out, "ram %u %u %u", total / 1024, total / 1024 - avail, avail);
            tf->r[0] = (uint32_t)copy_reply(current, out, tf->r[0], tf->r[1]);
        }
        break;
    }
    case SYS_SWAP: {
        unsigned op = tf->r[0];
        int rc;
        if (op == SWAP_OP_RAM) rc = swap_enable_ram(tf->r[2]);
        else if (op == SWAP_OP_SD) {
            char path[PROC_PATH];
            rc = copy_string_from_user(current, tf->r[1], path, sizeof path);
            if (!rc) rc = swap_enable_sd(path, tf->r[2]);
        } else if (op == SWAP_OP_OFF) rc = proc_swapoff();
        else if (op == SWAP_OP_STATUS) {
            unsigned v[5];
            char out[80];
            swap_stats(v);
            snprintf(out, sizeof out, "swap %u %u %u %u %u", v[0], v[1], v[2], v[3], v[4]);
            rc = copy_reply(current, out, tf->r[1], tf->r[2]);
        } else if (op == SWAP_OP_SHOW) {
            unsigned v[5];
            char out[MSG];
            swap_stats(v);
            unsigned n = 0;
            out[0] = 0;
            if (v[2])
                n = (unsigned)snprintf(out, sizeof out, "RAM %u/%u KiB", v[1], v[2]);
            const char *path = swap_sd_path();
            if (path)
                snprintf(out + n, sizeof out - n, "%s%s %u/%u KiB",
                         n ? "\n" : "", path, v[3], v[4]);
            if (!out[0]) strcpy(out, "No active swap");
            rc = copy_reply(current, out, tf->r[1], tf->r[2]);
        } else rc = -EINVAL_;
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_TTY:
        tf->r[0] = (uint32_t)current->tty;
        break;
    default:
        tf->r[0] = (uint32_t)-ENOSYS_;
        break;
    }
}

/* Separate major syscall families so the largest local buffer in an unrelated
 * case cannot inflate every kernel stack frame. In particular, FAT calls must
 * not carry network/service diagnostics and ELF setup buffers on their stack. */
static void handle_syscall(struct trapframe *tf)
{
    if (current->restricted && !restricted_call_allowed(tf)) {
        tf->r[0] = (uint32_t)-EPERM_;
        return;
    }
    if (tf->r[7] >= SYS_GETUID && tf->r[7] <= SYS_SETGID) {
        tf->r[0] = cred_call(current, tf->r[7], tf->r[0]);
        return;
    }
    if (current->cred.uid && !user_call_allowed(tf->r[7])) {
        tf->r[0] = -EPERM_;
        return;
    }
    switch(tf->r[7]) {
    case SYS_OPEN: handle_open_syscall(tf); return;
    case SYS_WRITE:
    case SYS_READCMD:
    case SYS_READ:
    case SYS_IOCTL:
    case SYS_ISATTY:
    case SYS_DUP:
    case SYS_READDIR:
    case SYS_FCNTL:
    case SYS_STAT:
    case SYS_ACCESS:
    case SYS_FSTAT:
    case SYS_FSYNC:
    case SYS_FTRUNCATE:
    case SYS_RENAME_NOREPLACE:
    case SYS_CLOSE:
    case SYS_FDTYPE:
    case SYS_PIPE2:
    case SYS_PIPE:
    case SYS_CHDIR:
    case SYS_GETCWD:
    case SYS_LSEEK:
    case SYS_GETDENTS_FULL:
    case SYS_GETDENTS:
    case SYS_MKDIR:
    case SYS_UNLINK:
    case SYS_RMDIR:
    case SYS_UTIME:
    case SYS_UMOUNT:
    case SYS_MOVE:
    case SYS_MOUNT:
    case SYS_FSTAB:
    case SYS_FSLOG:
        handle_io_syscall(tf); return;
    case SYS_EXIT:
    case SYS_YIELD:
    case SYS_ALLOC_PAGE:
    case SYS_FORK:
    case SYS_GETPID:
    case SYS_SLEEP_MS:
    case SYS_JOBCTL:
    case SYS_SPAWNVE_ATTR:
    case SYS_SPAWNVE:
    case SYS_SPAWN:
    case SYS_TIMES:
    case SYS_GETPPID:
    case SYS_SETPGID:
    case SYS_WAITPOSIX:
    case SYS_WAITPID:
    case SYS_WAIT:
    case SYS_EXECVE:
    case SYS_EXEC:
    case SYS_SIGMASK:
    case SYS_SIGACTION_POSIX:
    case SYS_SIGSUSPEND:
    case SYS_KILL_POSIX:
    case SYS_KILL:
    case SYS_SIGACTION:
    case SYS_SIGRETURN:
    case SYS_GETPGRP:
        handle_process_syscall(tf); return;
    case SYS_PKG:
    case SYS_TMP_SD:
        handle_package_syscall(tf); return;
    default: handle_other_syscall(tf); return;
    }
}

static int resume_proc(struct proc *p)
{
    uint32_t caught = caught_signals(p);
    if (p->blocked) {
        p->blocked = 0;
        if (caught) {
            p->sleeping = 0;
            p->waiting_ticket[0] = 0;
            p->tf->r[0] = p->tty_written ? p->tty_written : (uint32_t)-EINTR_;
            p->tty_written = 0;
            deliver_signals(p);
            return p->state == PROC_RUNNING;
        }
        handle_syscall(p->tf);
        if (p->state != PROC_RUNNING)
            return 0;
    } else if (caught) {
        deliver_signals(p);
        if (p->state != PROC_RUNNING)
            return 0;
    }
    deliver_signals(p);
    return p->state == PROC_RUNNING;
}

#ifdef PIOS_PAN
/* Link-time region containing only wolfCrypt C code. PiOS callbacks,
 * libc, FAT and lwIP are outside it and cannot be interrupted by this worker. */
extern const char __ssh_slice_begin[], __ssh_slice_end[];
static int ssh_running, ssh_complete;
static unsigned ssh_started, ssh_budget_ms;
/* The AES-GCM handshake was observed using over 15 KiB of the worker
 * stack, corrupting the preceding static kernel data with the old 8 KiB
 * allocation. Reserve one shared 32 KiB worker stack, not per connection.
 * Check a bottom red zone at every yield before reusing the continuation. */
enum { SSH_WORK_WORDS = 32768 / 4, SSH_TRAP_WORDS = 4096 / 4, SSH_STACK_GUARD = 8 };
static uint32_t ssh_work_stack[SSH_WORK_WORDS] __attribute__((aligned(8)));
static uint32_t ssh_trap_stack[SSH_TRAP_WORDS] __attribute__((aligned(8)));
static void ssh_stack_guard(int init)
{
    volatile uint32_t *work=ssh_work_stack, *trap=ssh_trap_stack;
    for (unsigned i=0;i<SSH_STACK_GUARD;i++) {
        if (init) {
            work[i]=trap[i]=0x51ac0ffeu;
        } else if (work[i]!=0x51ac0ffeu || trap[i]!=0x51ac0ffeu) {
            crash_mark(TRACE_STACK,0);
            klog("kernel","fault","sshd stack overflow");
            /* A damaged privileged continuation cannot safely be resumed. */
            for (;;) {}
        }
    }
}

static void ssh_worker_entry(void (*run)(void *), void *arg)
{
    run(arg);
    ssh_complete = 1;
    arch_sched_leave();
}

/* Called by the single service owner, outside a user timeslice. A separate
 * SYS-mode stack retains the vendor call; the SVC trap stack retains its CPU
 * registers. The normal scheduler owns all context switches. */
int proc_ssh_step(void (*run)(void *), void *arg)
{
    struct trapframe *tf = (void *)((char *)(ssh_trap_stack + SSH_TRAP_WORDS) - 80);
    if (run) {
        ssh_stack_guard(1);
        memset(tf, 0, 80);
        ssh_complete = 0;
        tf->r[0] = (uintptr_t)run;
        tf->r[1] = (uintptr_t)arg;
        tf->pc = (uintptr_t)ssh_worker_entry & ~1u;
        tf->sp_usr = (uintptr_t)(ssh_work_stack + SSH_WORK_WORDS);
        tf->cpsr = 0x5fu | (((uintptr_t)ssh_worker_entry & 1u) << 5);
    }
    /* Batch a few timer periods per SSH turn instead of bouncing through
     * MMU/user setup after every tick. Keep the tighter budget while a game
     * owns the LCD; even the idle budget still returns to the board loop. */
    ssh_started = cpu_now();
    ssh_budget_ms = fb_owner ? 8u : 12u;
    crash_mark(TRACE_SSH,0);
    ssh_running = 1;
    arch_sched_enter(tf);
    ssh_running = 0;
    ssh_stack_guard(0);
    if (ssh_complete) {
        /* Wipe saved registers and stack contents before any other client
         * can reuse these two dedicated stacks. */
        volatile unsigned *work = ssh_work_stack, *saved = ssh_trap_stack;
        for (unsigned i = 0; i < SSH_WORK_WORDS; i++) work[i] = 0;
        for (unsigned i = 0; i < SSH_TRAP_WORDS; i++) saved[i] = 0;
    }
    return ssh_complete;
}
#endif

static int user_slice_due(void)
{
    if (platform != VITA_BOARD) return 1;
#ifdef PIOS_PAN
    /* Capture a single slot in IRQ mode. Parsing stays in the radio task. */
    board_io_checkpoint();
    /* Run the network bottom half promptly, but guarantee user progress
     * across a continuous receive stream. */
    if (pan_rx_pending() && cpu_now() != slice_started) return 1;
#endif
    return cpu_now() - slice_started >= 3u;
}

/* Leave the user dispatch loop before picking another task. In particular,
 * an explicit yield must not immediately reinstall the same address space
 * while a display submission or network packet waits for the board loop. */
static void return_to_scheduler(void)
{
    current->state = PROC_READY;
    capture_sliced_child(current);
    switch_current(NULL);
    mmu_switch_user(0);
    arch_sched_leave();
}

struct trapframe *trap_dispatch(struct trapframe *tf)
{
#ifdef PIOS_NOR_BOOT
    if (tf->kind>=TRAP_DABT && (tf->cpsr&31u)!=0x10u)
        crash_fault(tf,current ? current->pid : 0);
#endif
    /* Acknowledge before handling either user or privileged service IRQs.
     * Shared display buffers are never touched here. */
    int io_done = tf->kind == TRAP_IRQ && display_irq();
#ifdef PIOS_PAN
    if (tf->kind == TRAP_IRQ && audio_dma_irq()) io_done = 1;
    if (tf->kind == TRAP_IRQ && pan_mail_irq()) io_done = 1;
#endif
#ifdef PIOS_PAN
    if (ssh_running && (tf->cpsr & 0x1fu) == 0x1fu) {
        /* Hardware IRQ may arrive inside a callback. Acknowledge it there
         * but do not switch away with a shared subsystem on the stack. */
        if (tf->kind != TRAP_IRQ) {
            /* Cannot safely unwind arbitrary library frames. Match the
             * kernel's fail-closed behavior for this privileged context. */
            klog("kernel", "fault", "sshd service");
            for (;;) {}
        }
        if (arch_timer_ack() && tf->pc >= (uintptr_t)__ssh_slice_begin &&
            tf->pc < (uintptr_t)__ssh_slice_end &&
            (platform != VITA_BOARD || cpu_now() - ssh_started >= ssh_budget_ms))
            arch_sched_leave();
        return tf;
    }
#endif
    if (!current)
        arch_sched_leave();
    charge_cpu(cpu_now());
    accounting_kernel = 1;
    current->tf = tf;
    current->clean_pin=0;
    switch (tf->kind) {
    case TRAP_SWI:
        handle_syscall(tf);
        /* IRQs are masked during SVC. Account for long writes at the
         * syscall exit as well as on user timer interrupts. */
        if (platform == VITA_BOARD && current &&
            ((tf->r[7] == SYS_YIELD && current->state == PROC_READY) ||
             (current->state == PROC_RUNNING && cpu_now() - slice_started >= 3u)))
            return_to_scheduler();
        break;
    case TRAP_IRQ: {
        int tick = arch_timer_ack();
        if (tick) {
            ++proc_ticks;
            ++current->cpu_ticks;
        }
        if (current->state == PROC_RUNNING && (tf->cpsr & 0x1fu) == 0x10u &&
            (io_done || (tick && user_slice_due())))
            return_to_scheduler();
        break;
    }
    case TRAP_DABT:
    case TRAP_PABT:
    case TRAP_UND:
        if ((tf->cpsr & 0x1fu) != 0x10u) {
            klog("kernel", "fault",
                 tf->kind == TRAP_DABT   ? "dabt"
                 : tf->kind == TRAP_PABT ? "pabt"
                                         : "und");
            switch_current(NULL);
            arch_sched_leave();
        }
        if (tf->kind != TRAP_UND) {
            uint32_t va = (tf->kind == TRAP_PABT ? tf->pc : tf->far) & ~(uint32_t)(PAGE_SIZE - 1u);
            /* ARM926 small-page translation faults have status 7. A real
             * permission/alignment/external abort still takes SIGSEGV. */
            if ((tf->fsr & 15u) == 7u) {
                for (unsigned i = 0; i < current->n_pages; ++i) {
                    struct user_page *u=&current->user_pages[i];
                    if (u->va==va && ((u->pa & SWAPPED) || (!u->pa && u->file_ref))) {
                        if ((u->pa & SWAPPED) && swap_prefetch((unsigned)(u->pa>>1))) {
                            current->state=PROC_BLOCKED;
                            goto dispatch;
                        }
                        int rc=page_in_internal(current,i,1,1);
                        if (rc == -ENOMEM_) {
                            /* A mandatory fault cannot return errno. Use the
                             * emergency reserve before invoking global OOM. */
                            if (page_free_count()) rc = page_in_internal(current,i,0,0);
                            else if (oom_kill(1)) {
                                if (current->state == PROC_ZOMBIE) goto dispatch;
                                rc = page_in_internal(current,i,0,0);
                            }
                            if (rc == -ENOMEM_) {
                                klog("oom", "fault", "no usable frame");
                                current->term_sig = SIGKILL;
                                proc_terminate(current, 128 + SIGKILL);
                                goto dispatch;
                            }
                        }
                        if (!rc) {
                            /* Page reads can take a full board slice. Give
                             * Bluetooth, display and peers time between
                             * faults just as after a long storage syscall. */
                            if (platform==VITA_BOARD && user_slice_due()) {
                                current->clean_pin=va;
                                return_to_scheduler();
                            }
                            charge_cpu(cpu_now());accounting_kernel=0;return tf;
                        }
                        klog(u->file_ref ? "vm" : "swap", "page-in", errno_text(rc));
                        break;
                    }
                }
            }
        }
        char detail[64];
        snprintf(detail, sizeof detail, "pid=%d trap=%u pc=%x fsr=%x far=%x",
                 current->pid, tf->kind, tf->pc, tf->fsr, tf->far);
        klog("proc", "fault", detail);
        int sig = tf->kind == TRAP_UND ? SIGILL : SIGSEGV;
        /* A synchronous machine fault cannot be deferred into a retry loop. */
        if ((current->sig_mask & (1u << sig)) || current->sig_handler[sig] == 1) {
            current->term_sig = sig;
            proc_terminate(current, 128 + sig);
        } else current->sig_pending |= 1u << sig;
        break;
    }

dispatch:
    for (;;) {
        if (current && current->state == PROC_RUNNING && resume_proc(current)) {
            charge_cpu(cpu_now());accounting_kernel=0;return current->tf;
        }
        struct proc *next = pick_next();
        if (!next) {
            mmu_switch_user(0);
            switch_current(NULL);
            arch_sched_leave();
        }
        switch_current(next);
        current->state = PROC_RUNNING;
        mmu_switch_user(current->l2_table);
    }
}

static void reap_orphans(void)
{
    for (struct proc *p = procs, *next; p; p = next) {
        next = p->next;
        if (p != current && p->state == PROC_ZOMBIE &&
            (p->tty == -2 || p->disowned) && !proc_by_pid(p->waiting_pid) &&
            (!p->ppid || !proc_by_pid(p->ppid) || proc_by_pid(p->ppid)->is_shell))
            proc_reap(p);
    }
}

static void proc_dispatch(void)
{
    if (reap_ptms) collect_ptms();
    reap_orphans();
    if (!swap_busy()) {
        for (struct proc *p=procs;p;p=p->next)
            if (waiting_swap(p))
                p->state=PROC_READY;
    }
    for (;;) {
        struct proc *next = pick_next();
        if (!next) {
            /* A poll with no runnable user never installed a mapping.
             * A failed resume, however, still owns the previous L2. */
            if (current) {
                switch_current(NULL);
                mmu_switch_user(0);
            }
            return;
        }
        switch_current(next);
        current->state = PROC_RUNNING;
        mmu_switch_user(current->l2_table);
        if (resume_proc(current))
            break;
    }
    slice_started = cpu_now();
    charge_cpu(slice_started); accounting_kernel=0;
    crash_mark(TRACE_PROC,current->pid);
    arch_sched_enter(current->tf);
    reap_orphans();
}

__attribute__((noinline, used)) void proc_run(void)
{
    proc_dispatch();
}

static void proc_run_tty(int tty)
{
    dispatch_tty = tty;
    proc_dispatch();
    dispatch_tty = -1;
}

/* ---------------- Console TTY queues and USR shell ---------------- */

void tty_console_input(int tty, const char *line)
{
    struct ttybuf *buf = find_tty(tty);
    if (!buf || !line) return;
    for (const char *p = line;; ++p) {
        char c = *p;
        if (!c)
            c = '\n';
        if (buf->in_count >= TTY_IN_CAP)
            break;
        buf->in[buf->in_tail] = c;
        buf->in_tail = (buf->in_tail + 1) % TTY_IN_CAP;
        buf->in_count++;
        if (c == '\n')
            break;
    }
    proc_wake_blocked();
}

/* The handset edits multi-tap input before submitting canonical lines. */
__attribute__((noinline, used)) int tty_keypad_reading(int tty)
{
    struct pty *local = find_keypad(tty);
    if (!local) return 0;
    for (struct proc *p = procs; p; p = p->next) {
        if (p->tty != tty || p->background || !p->blocked ||
            p->state == PROC_STOPPED || p->tf->r[7] != SYS_READ) continue;
        unsigned fd = p->tf->r[0];
        if (fd < MAX_FDS && p->fds[fd].type == FD_CONSOLE)
            return (local->attr.c_lflag & ICANON) ? 1 : 2;
    }
    return 0;
}

int tty_local_reading(void) { return tty_keypad_reading(TTY_LOCAL); }

__attribute__((noinline, used)) void tty_keypad_input(int tty, const char *text, unsigned char end)
{
    struct pty *local = find_keypad(tty);
    if (!local) return;
    unsigned flags = local->attr.c_lflag;
    local->attr.c_lflag &= ~ECHO; /* already displayed by the keypad editor */
    int sig;
    while (*text) pty_receive(local, *text++, &sig);
    pty_receive(local, end, &sig);
    local->attr.c_lflag = flags;
    if (sig) signal_group(tty, local->foreground, sig);
    proc_wake_blocked();
}

void tty_local_input(const char *text, unsigned char end)
{
    tty_keypad_input(TTY_LOCAL, text, end);
}

int tty_console_read(int tty, void *buf, uint32_t len)
{
    struct ttybuf *t = find_tty(tty);
    if (!t) return tty < 0 ? 0 : -EBADF_;
    if (current && current->background) {
        signal_group(tty, current->pgid, SIGTTIN);
        if (current->state == PROC_STOPPED) current->blocked = 1;
        return -EINTR_;
    }
    struct pty *local = find_keypad(tty);
    if (local && current && current->tf->r[7] == SYS_READ)
        return pty_slave_read(local, buf, len);
    if (t->pty) {
        if (current && current->is_shell) t->pty->foreground = current->pgid;
        return pty_slave_read(t->pty, buf, len);
    }
    if (!t->in_count)
        return -EAGAIN_;
    if (!len)
        return 0;
    char *dst = (char *)buf;
    uint32_t n = 0;
    while (n < len && t->in_count) {
        dst[n++] = t->in[t->in_head];
        t->in_head = (t->in_head + 1) % TTY_IN_CAP;
        t->in_count--;
    }
    return (int)n;
}

/* Wire replies are NUL-terminated ASCII. Keep arbitrary app bytes intact. */
static int needs_encoding(const char *s, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        if (!s[i] || (unsigned char)s[i] > 127 || s[i] == 30) return 1;
    return 0;
}

int tty_console_write(int tty, const void *buf, uint32_t len)
{
    const char *src = (const char *)buf;
    if (tty < 0) {
        uint32_t space = (uint32_t)(sizeof proc_stdout - 1u - proc_stdout_len);
        uint32_t copy = len < space ? len : space;
        if (copy) {
            memcpy(proc_stdout + proc_stdout_len, src, copy);
            proc_stdout_len += copy;
            proc_stdout[proc_stdout_len] = 0;
        }
        return (int)len;
    }
    struct ttybuf *t = find_tty(tty);
    if (!t) return -EBADF_;
    if (t->pty) {
        int n = pty_slave_write(t->pty, buf, len);
        if (n > 0) {
            int id = ptm_owner_of(tty, (int)t->session);
            struct proc *owner = id ? proc_by_pid(id) : NULL;
            if (owner && owner->state == PROC_BLOCKED && waiting_ptm(owner)) owner->state = PROC_READY;
        }
        return n;
    }
    if (current && current->background) {
        unsigned room = sizeof t->background - t->bg_len;
        if (len > room) len = room;
        memcpy(t->background + t->bg_len, src, len);
        t->bg_len += len;
        return len;
    }
    int job = t->job_live && current &&
              (current->pgid == t->foreground_pgid || current->pid == t->job_parent);
    char *dst = job ? t->job_out : t->out;
    unsigned *n = job ? &t->job_len : &t->out_len;
    unsigned cap = job ? sizeof t->job_out : sizeof t->out;
    unsigned room = cap - 1 - *n;
    if (!job && current && needs_encoding(src, len)) {
        capture_sliced_child(current);
        if (t->job_live) {
            dst = t->job_out;
            n = &t->job_len;
            room = sizeof t->job_out - 1 - *n;
        }
    }
    if (len > room) len = room;
    if (len) memcpy(dst + *n, src, len);
    *n += len;
    dst[*n] = 0;
    return (int)len;
}

static void wake_writers(int tty)
{
    for (struct proc *p = procs; p; p = p->next)
        if (p->tty == tty && p->state == PROC_BLOCKED && p->blocked &&
            p->tf->r[7] == SYS_WRITE && p->tf->r[0] < MAX_FDS &&
            p->fds[p->tf->r[0]].type == FD_CONSOLE)
            p->state = PROC_READY;
}

void tty_drain(int tty, char *out, int hex)
{
    struct ttybuf *t = find_tty(tty);
    *out = 0;
    if (!t || !t->bg_len) return;
    unsigned n = (MSG - 1) / (hex ? 2 : 1);
    if (n > t->bg_len) n = t->bg_len;
    for (unsigned i = 0; i < n; i++) {
        unsigned char c = t->background[i];
        if (hex) {
            static const char digits[] = "0123456789abcdef";
            *out++ = digits[c >> 4];
            *out++ = digits[c & 15];
        } else *out++ = c ? c : '.';
    }
    *out = 0;
    t->bg_len -= n;
    memmove(t->background, t->background + n, t->bg_len);
    wake_writers(tty);
}

static struct proc *find_shell(int tty);

static int reading_command(const struct proc *sh)
{
    if (!sh) return 1;
    /* A nested interactive shell can own the prompt. A normal stdin read
     * (e.g. cat) must never publish a prompt on its behalf. */
    for (unsigned depth = 0; sh && sh->blocked && depth < proc_count; depth++) {
        if (sh->tf->r[7] == SYS_READCMD) return 1;
        if (sh->tf->r[7] != SYS_WAIT && sh->tf->r[7] != SYS_WAITPID) return 0;
        sh = proc_by_pid(sh->waiting_pid);
    }
    return 0;
}

static void progress_foreground(struct ttybuf *t)
{
    if (!t->job_live) return;
    struct proc *p = proc_by_pid(t->job_pid);
    struct proc *owner = proc_by_pid(t->job_parent);
    int tty = owner ? owner->tty : p ? p->tty : -1;
    struct proc *sh = find_shell(tty);
    if ((p && group_state(p) == PROC_READY) || (sh && sh->state == PROC_READY))
        proc_run_tty(tty);
    if (reading_command(find_shell(tty))) {
        reap_orphans();
        t->job_live = 0;
        t->foreground_pgid = 0;
        if (!t->job_len && t->job_status >= 128) {
            strcpy(t->job_out, "ECANCELED");
            t->job_len = sizeof "ECANCELED" - 1;
        }
    }
}

void tty_foreground(int tty, const char *id, int interrupt, char *reply)
{
    strcpy(reply, "ENOENT");
    struct ttybuf *t = find_tty(tty);
    if (!t || !id) return;
    if (!*t->job || strcmp(t->job, id)) return;
    if (interrupt && t->job_live) {
        struct proc *target = proc_by_pid(t->job_pid);
        struct proc *sh = find_shell(tty);
        if (target && target->background && sh && sh->blocked &&
            sh->waiting_pid == target->pid) {
            /* wait does not promote a background group to foreground. */
            sh->waiting_pid = sh->blocked = 0;
            sh->tf->r[0] = (uint32_t)-EINTR_;
            sh->state = PROC_READY;
        } else {
            signal_group(tty, t->foreground_pgid, interrupt == 2 ? SIGTSTP : SIGINT);
        }
    }
    progress_foreground(t);
    /* stdout and stderr share the terminal. Drain before resuming writers.
     * Keep the original single-reply fast path for short commands. */
    int binary = needs_encoding(t->job_out, t->job_len);
    if (binary || (t->job_live && t->job_len) || t->job_len > MSG - sizeof TTY_JOB_DONE) {
        unsigned n = t->job_len;
        if (binary) {
            static const char hex[] = "0123456789abcdef";
            unsigned room = (MSG - sizeof TTY_JOB_BYTES) / 2;
            if (n > room) n = room;
            strcpy(reply, TTY_JOB_BYTES);
            char *out = reply + sizeof TTY_JOB_BYTES - 1;
            for (unsigned i = 0; i < n; i++) {
                unsigned byte = (unsigned char)t->job_out[i];
                *out++ = hex[byte >> 4];
                *out++ = hex[byte & 15];
            }
            *out = 0;
        } else {
            unsigned room = MSG - sizeof TTY_JOB_LOG;
            if (n > room) n = room;
            strcpy(reply, TTY_JOB_LOG);
            memcpy(reply + sizeof TTY_JOB_LOG - 1, t->job_out, n);
            reply[sizeof TTY_JOB_LOG - 1 + n] = 0;
        }
        t->job_len -= n;
        memmove(t->job_out, t->job_out + n, t->job_len + 1);
        wake_writers(tty);
    } else if (t->job_live) {
        const struct proc *p = proc_by_pid(t->job_pid);
        net_foreground_status(t->job_pid, p && p->waiting_ticket[0] ? p->waiting_ticket : id, reply);
    } else {
        strcpy(reply, TTY_JOB_DONE);
        strcat(reply, t->job_out);
    }
}

static struct proc *find_shell(int tty)
{
    for (struct proc *p = procs; p; p = p->next) {
        if (p->state != PROC_ZOMBIE && p->is_shell &&
            p->tty == tty)
            return p;
    }
    return NULL;
}

static void reap_shell_zombies(void)
{
    for (struct proc *p = procs; p;) {
        struct proc *next = p->next;
        if (p->is_shell && !p->ppid && p->state == PROC_ZOMBIE) proc_reap(p);
        p = next;
    }
}

static int spawn_shell(int tty, const char *command)
{
    if (!sh_elf_len)
        return -ENOENT_;
    reap_shell_zombies();
    int login = tty >= TTY_FIRST_TAB && !tty_vt_number(tty);
#ifndef PIOS_PAN
    login = login && direct_login();
#endif
    int local = tty_vt_number(tty) != 0;
    struct tab *master = find_tab(tty);
    int owner = master && master->owner > 0 ? master->owner : 0;
    if (owner) login = 1;
    struct proc *seat=owner?proc_by_pid(owner):NULL;
    unsigned uid=seat?seat->cred.uid:0;
    int rc = prepare_args((login || local) && !command ? "-sh" : "sh", 0, 0);
    if (!rc && command) rc = startup_append(&startup.argv, "-c");
    if (!rc && command) rc = startup_append(&startup.argv, command);
    if (!rc) rc=pios_account_environment(uid,startup_account_pair);
    if (!rc && (local || owner)) rc = startup_append(&startup.env, "DISPLAY=:0");
    if (!rc && login && !owner && !command)
        rc = startup_append(&startup.env,"PIOS_REMOTE=1");
    if (!rc && owner) rc = startup_append(&startup.env, "TERM=vt100");
    int pages = rc ? rc : startup_stack_pages(2, &startup);
    int pid = pages;
    if (pages > 0) {
        rc = load_elf_path(NULL, "/", "/bin/sh", (unsigned)pages);
        pid = rc ? rc : spawn_image(&load_tmp, tty, owner, "sh", 1, NULL, &startup);
    }
    reset_startup();
    if (pid > 0 && (login || local)) {
        struct proc *sh = proc_by_pid(pid);
        /* Keep the actual, usable /tmp cwd if the SD home cannot be opened.
         * HOME describes the account, not whichever directory was available. */
        if(seat)sh->cred=seat->cred; /* PTY descriptors belong to this seat, not UID 0. */
        char home[24];pios_account_home(uid,home);
        if (vfs_chdir(sh, home) == -ENOENT_ &&
            !(uid?vfs_mkdir(sh,home):sd_create_root_home()))
            (void)vfs_chdir(sh, home);
    }
    return pid;
}

int tty_vt_login(int tty)
{
    if (!tty_vt_number(tty) || !find_tty(tty)) return -EINVAL_;
    if (find_shell(tty)) return 0;
    int pid = spawn_shell(tty, NULL);
    if (pid > 0) find_tty(tty)->login_pending = 1;
    return pid;
}

/* A login can produce output and create a foreground child before any
 * keystroke calls shell_service(). Give the console the same foreground
 * ticket as a manually submitted command, or drain the startup text.
 * Remote sessions and ordinary submitted commands keep their existing paths. */
void tty_vt_login_output(int tty, char *reply)
{
    *reply = 0;
    struct ttybuf *t = tty_vt_number(tty) ? find_tty(tty) : NULL;
    if (!t || !t->login_pending) return;
    struct proc *sh = find_shell(tty);
    if (!t->job_live && sh && sh->blocked && sh->waiting_pid) {
        char id[NET_TICKET + 1];
        snprintf(id, sizeof id, "%08x", (unsigned)(0x80000000u | deferred_sequence++));
        capture_foreground(sh, id);
        if (t->job_live) {
            t->foreground_pgid = sh->waiting_pid;
            t->job_pid = sh->waiting_pid;
            capture_waiting_child(sh);
        }
    }
    if (t->job_live) {
        strcpy(reply, TTY_JOB_PREFIX);
        strcat(reply, t->job);
        t->login_pending = 0; /* Handed off to the normal console job watcher. */
        return;
    }
    unsigned n = t->out_len;
    for (unsigned i = 0; i < n; ++i) reply[i] = t->out[i] ? t->out[i] : '.';
    reply[n] = 0;
    t->out_len = 0;
    t->out[0] = 0;
    if (n) wake_writers(tty);
    if (reading_command(sh)) t->login_pending = 0;
}

const char *tty_vt_shortcut(int tty,unsigned key)
{
    unsigned vt=tty_vt_number(tty);
    return vt && key=='0' && local_aux[vt-1][0]?local_aux[vt-1]:NULL;
}

/* A physical shortcut is an ordinary child of this VT's login shell, in
 * its own group. Do not consume the shell's pending job/redirections or
 * steal its input. Keep stderr for normal, local background diagnostics. */
int tty_vt_launch_background(int tty, const char *path)
{
    if (!tty_vt_number(tty) || !find_tty(tty)) return -ENODEV_;
    struct proc *shell = find_shell(tty);
    if (!shell) return -ENODEV_;
    int pid = proc_spawn_path(path, 2, tty, shell->pid);
    if (pid < 0) return pid;
    struct proc *p = proc_by_pid(pid);
    p->fds[0].type = p->fds[1].type = FD_NULL;
    p->background = p->disowned = 1;
    return pid;
}

/* Only called in the outer cooperative loop, never from a trap or an IRQ.
 * No child can escape its terminal: fork/spawn/exec preserve the tty. */
static void close_tab(struct tab **link)
{
    struct tab *tab = *link;
    int tty = tab->tty;
    struct proc *sh = proc_by_pid((int)tab->buf.session);
    if (sh) { sh->term_sig = SIGHUP; proc_terminate(sh, 128 + SIGHUP); }
    reap_orphans();
    /* Terminating a parent may reap children, so restart the walk. */
    for (;;) {
        struct proc *p = procs;
        while (p && p->tty != tty) p = p->next;
        if (!p) break;
        p->term_sig = SIGTERM; proc_terminate(p, 128 + SIGTERM);
        proc_reap(p);
    }
    *link = tab->next;
    free(tab->buf.pty);
    free(tab);
}

void tty_session_close(int tty)
{
    struct tab **link = &tabs;
    while (*link && (*link)->tty < tty) link = &(*link)->next;
    if (*link && (*link)->tty == tty && !(*link)->owner) close_tab(link);
}

static void collect_ptms(void)
{
    /* Closing a master while tearing down a process may close nested
     * masters too. Defer releasing their jobs until outside all syscalls. */
    do {
        reap_ptms = 0;
        struct tab **link = &tabs;
        while (*link) {
            if ((*link)->owner == -1) close_tab(link);
            else link = &(*link)->next;
        }
    } while (reap_ptms);
}

void tty_sessions_reset(void)
{
    struct tab **link = &tabs;
    while (*link) {
        if (!(*link)->owner) close_tab(link);
        else link = &(*link)->next;
    }
}

int tty_session_open(void) { return tty_session_exec(NULL, NULL); }

int tty_session_result(int tty)
{
    struct ttybuf *t = find_tty(tty);
    return t ? t->result : 255;
}

enum { COMMAND_RESERVE = 8 };

static int new_tab(struct tab **result)
{
    if (page_free_count() <= COMMAND_RESERVE) return -ENOMEM_;
    struct tab **link = &tabs;
    int tty = TTY_FIRST_TAB;
    while (*link && (*link)->tty == tty) {
        if (tty == TTY_VT_BASE - 1) return -ENOSPC_;
        ++tty;
        link = &(*link)->next;
    }
    struct tab *tab = kmalloc(MEM_TTY, sizeof *tab);
    if (!tab) return -ENOMEM_;
    memset(tab, 0, sizeof *tab);
    tab->buf.result = -1;
    tab->tty = tty;
    tab->next = *link;
    *link = tab;
    *result = tab;
    return 0;
}

int ptm_open(struct proc *owner, int fd)
{
    if (!tty_device_access(owner)) return -EACCES_;
    struct tab *tab;
    int rc = new_tab(&tab);
    if (rc < 0) return rc;
    tab->owner = owner->pid;
    tab->fd = fd;
    struct pty *p = kmalloc(MEM_TTY, sizeof *p);
    if (!p) { ptm_close(owner, fd); return -ENOMEM_; }
    tab->buf.pty = p;
    pty_init(p, 0, (struct winsize){24,80,0,0});
    return 0;
}

void ptm_close(const struct proc *owner, int fd)
{
    struct tab *tab = owned_master(owner, fd);
    if (!tab) return;
    tab->owner = -1;
    reap_ptms = 1;
}

static int ptm_ioctl(struct proc *owner, int fd, unsigned op, uint32_t arg)
{
    struct tab *tab = owned_master(owner, fd);
    if (!tab) return -EBADF_;
    struct pty *p = tab->buf.pty;
    if (op == TIOCGWINSZ) return copy_to_user(owner, arg, &p->size, sizeof p->size);
    if (op == PTM_WINSIZE) {
        struct winsize size;
        if (copy_from_user(owner, arg, &size, sizeof size)) return -EFAULT_;
        if (!size.ws_row || !size.ws_col) return -EINVAL_;
        p->size = size;
        signal_group(tab->tty, p->foreground, SIGWINCH);
        return 0;
    }
    if (op == PTM_WAIT) {
        int ready = p->used ? PTM_OUTPUT : 0;
        if (tab->buf.result >= 0) ready |= PTM_HUP;
        if (process_input_pending(owner->pid)) ready |= PTM_INPUT;
        if (arg > 0x7fffffff) return -EINVAL_;
        if (!ready && arg) {
            if (!owner->sleeping) { owner->sleeping = 1; owner->wake_ms = uptime_ms + arg; }
            if ((int32_t)(uptime_ms - owner->wake_ms) < 0) return -EAGAIN_;
        }
        owner->sleeping = 0;
        return ready;
    }
    if (op != PTM_START) return -ENOTTY_;
    if (tab->buf.session) return -EBUSY_;
    int pid;
    if (!arg) pid = spawn_shell(tab->tty, NULL);
    else {
        struct ptm_exec req;
        char path[PROC_PATH];
        if (copy_from_user(owner, arg, &req, sizeof req)) return -EFAULT_;
        int rc = copy_string_from_user(owner, (uintptr_t)req.path, path, sizeof path);
        if (!rc) rc = prepare_args(base_name(path), req.argc, (uintptr_t)req.argv);
        if (!rc) rc = prepare_env((uintptr_t)req.envp);
        int pages = rc ? rc : startup_stack_pages(2, &startup);
        if (pages > 0) rc = load_elf_path(owner, owner->cwd, path, (unsigned)pages);
        else rc = pages;
        if (rc) { reset_startup(); return rc; }
        pid = spawn_image(&load_tmp, tab->tty, owner->pid, base_name(path),
                          !strcmp(path,"/bin/sh"), NULL, &startup);
        reset_startup();
        if (pid > 0) {
            struct proc *child=proc_by_pid(pid);child->cred=owner->cred;
            memcpy(child->cwd,owner->cwd,sizeof child->cwd);
        }
    }
    if (pid <= 0) return pid;
    if (page_free_count() < COMMAND_RESERVE) {
        struct proc *child = proc_by_pid(pid);
        child->term_sig = SIGTERM; proc_terminate(child, 128 + SIGTERM);
        proc_reap(child);
        return -ENOMEM_;
    }
    p->session = p->foreground = pid;
    tab->buf.session = (unsigned)pid;
    return pid;
}

int tty_session_exec(const char *command, struct pfd *peer)
{
    struct tab *tab;
    int rc = new_tab(&tab);
    if (rc < 0) return rc;
    int tty = tab->tty;
    int pid = spawn_shell(tty, command);
    if (pid < 0) {
        tty_session_close(tty);
        return pid;
    }
    tab->buf.session = (unsigned)pid;
    if (page_free_count() < COMMAND_RESERVE) {
        tty_session_close(tty);
        return -ENOMEM_;
    }
    if (peer) {
        for (int fd = 0; fd < 3; fd++) {
            int rc = fd_pipe_stdio(proc_by_pid(pid), fd, &peer[fd]);
            if (rc < 0) {
                while (fd) pipe_end_close(&peer[--fd]);
                tty_session_close(tty);
                return rc;
            }
        }
    }
    return pid;
}

int tty_session_lookup(unsigned id)
{
    for (struct tab *tab = tabs; id && tab; tab = tab->next)
        if (!tab->owner && tab->buf.session == id) return tab->tty;
    return -1;
}

static int unhex(const char *s, unsigned n)
{
    int value = 0;
    while (n--) {
        unsigned c = *s++;
        if (c >= '0' && c <= '9') c -= '0';
        else if (c >= 'a' && c <= 'f') c -= 'a' - 10;
        else return -1;
        value = value * 16 + c;
    }
    return value;
}

/* One authenticated master per private session. Never mix command RPC
 * replies with the byte stream after the terminal has switched modes. */
void tty_master(int tty, const char *cmd, char *reply)
{
    struct tab *tab = find_tab(tty);
    struct ttybuf *t = tab && !tab->owner ? &tab->buf : NULL;
    struct proc *sh = find_shell(tty);
    strcpy(reply, "EINVAL");
    if (!t || !t->session) return;
    if (!strncmp(cmd, "@pty ", 5)) {
        if (!sh || strlen(cmd) != 13) return;
        int rows = unhex(cmd + 5, 4), cols = unhex(cmd + 9, 4);
        if (rows <= 0 || cols <= 0) return;
        struct winsize size = {rows, cols, 0, 0};
        if (!t->pty) {
            if (t->job_live || sh->waiting_pid || t->in_count) return;
            t->pty = kmalloc(MEM_TTY, sizeof *t->pty);
            if (!t->pty) { strcpy(reply, "ENOMEM"); return; }
            pty_init(t->pty, sh->pgid, size);
            if (sh->blocked && sh->tf->r[7] == SYS_READCMD) {
                sh->blocked = 0;
                sh->tf->r[0] = -EINTR_;
                sh->state = PROC_READY;
            }
        } else {
            t->pty->size = size;
            signal_group(tty, t->pty->foreground, SIGWINCH);
        }
        strcpy(reply, "OK");
        return;
    }
    struct pty *p = t->pty;
    if (!p || strncmp(cmd, "@io", 3)) return;
    cmd += 3;
    unsigned len = strlen(cmd);
    if (len % 2 || len > 108) return;
    unsigned char input[54], data[(MSG - 4) / 2];
    for (unsigned i = 0; i < len/2; i++) {
        int byte = unhex(cmd + 2*i, 2);
        if (byte < 0) return;
        input[i] = byte;
    }
    unsigned consumed = len/2;
    int closed;
    int got = tty_master_io(tty, input, &consumed, data, sizeof data, &closed);
    if (got < 0) return;
    unsigned n = got;
    static const char digits[] = "0123456789abcdef";
    reply[0] = closed ? '-' : '+';
    reply[1] = digits[consumed >> 4];
    reply[2] = digits[consumed & 15];
    for (unsigned i = 0; i < n; i++) {
        reply[3+i*2] = digits[data[i] >> 4];
        reply[4+i*2] = digits[data[i] & 15];
    }
    reply[3+n*2] = 0;
}

/* Both the transport and a userspace master feed exactly the same line
 * discipline. Never enter the scheduler recursively from a user syscall. */
static unsigned master_feed(int tty, struct pty *p, struct proc *sh,
                            const uint8_t *input, unsigned len)
{
    unsigned consumed = 0;
    while (sh && consumed < len) {
        int sig;
        unsigned char byte = input[consumed];
        if (!pty_receive(p, byte, &sig)) break;
        consumed++;
        if (sig && (p->foreground != p->session || !sh->is_shell)) signal_group(tty, p->foreground, sig);
        else if (sig && sh->blocked && sh->tf->r[7] == SYS_READCMD) {
            sh->blocked = 0;
            sh->tf->r[0] = -EINTR_;
            sh->state = PROC_READY;
        }
        /* Give the shell a chance to restore cooked mode before a paste
         * supplies stdin for the next process. */
        if (p->foreground == p->session && (byte == '\r' || byte == '\n' || sig)) break;
    }
    if (consumed)
        for (struct proc *q = procs; q; q = q->next)
            if (q->tty == tty && q->state == PROC_BLOCKED &&
                (q->tf->r[7] == SYS_READ || q->tf->r[7] == SYS_READCMD ||
                 (q->tf->r[7] == SYS_IOCTL && q->tf->r[1] == TIOCALTWAIT)))
                q->state = PROC_READY;
    return consumed;
}

static unsigned master_drain(int tty, struct pty *p, uint8_t *data, unsigned capacity)
{
    unsigned n = pty_master_read(p, data, capacity);
    if (n) {
        wake_writers(tty);
        if (!p->used)
            for (struct proc *q = procs; q; q = q->next)
                if (q->tty == tty && q->state == PROC_BLOCKED && q->tf->r[7] == SYS_IOCTL)
                    q->state = PROC_READY;
    }
    return n;
}

int ptm_write(const struct proc *owner, int fd, const void *input, unsigned len)
{
    struct tab *tab = owned_master(owner, fd);
    if (!tab) return -EBADF_;
    if (!len) return 0;
    if (tab->buf.result >= 0) return -EPIPE_;
    struct proc *sh = proc_by_pid((int)tab->buf.session);
    unsigned n = master_feed(tab->tty, tab->buf.pty, sh, input, len);
    return n ? (int)n : -EAGAIN_;
}

int ptm_read(const struct proc *owner, int fd, void *buf, unsigned len)
{
    struct tab *tab = owned_master(owner, fd);
    if (!tab) return -EBADF_;
    unsigned n = master_drain(tab->tty, tab->buf.pty, buf, len);
    return n || !len || tab->buf.result >= 0 ? (int)n : -EAGAIN_;
}

/* Native transport interface. Only the legacy command framing needs hex. */
int tty_master_io(int tty, const uint8_t *input, unsigned *len, uint8_t *data,
                  unsigned capacity, int *closed)
{
    struct tab *tab = find_tab(tty);
    if (!tab || tab->owner || !tab->buf.session || !tab->buf.pty) return -EINVAL_;
    struct pty *p = tab->buf.pty;
    struct proc *sh = find_shell(tty);
    unsigned n = master_feed(tty, p, sh, input, *len);
    /* Retain the host-side cooked-mode handoff, outside syscall context. */
#ifdef PIOS_PAN
    if (n)
#endif
        proc_run_tty(tty);
    *len = n;
    unsigned got = master_drain(tty, p, data, capacity);
    *closed = !(n ? find_shell(tty) : sh) && !p->used;
    return (int)got;
}

__attribute__((noinline, used)) void shell_service(int tty, const char *input, char *reply)
{
    struct ttybuf *t = find_tty(tty);
    if (!t) {
        strcpy(reply, "EINVAL");
        return;
    }
    if (t->pty) { strcpy(reply, "EBUSY: pty"); return; }
    progress_foreground(t);
    if (t->job_live) {
        strcpy(reply, "EBUSY: foreground");
        return;
    }
    t->login_pending = 0; /* This command now owns the synchronous reply. */
    struct proc *sh = find_shell(tty);
    if (!sh) {
        if (tty >= TTY_FIRST_TAB && !tty_vt_number(tty)) {
            /* An exited private shell is never implicitly resurrected. */
            strcpy(reply, "ENOTCONN: terminal closed");
            return;
        }
        int pid = spawn_shell(tty, NULL);
        if (pid < 0) {
            klog("proc", "shell", "failed");
            strcpy(reply, "ENOMEM");
            return;
        }
    }
    t->out_len = 0;
    t->out[0] = 0;
    tty_console_input(tty, input);
    proc_run_tty(tty);
    /* An IRQ during shell input or spawn can end dispatch before there
     * is a child to own a foreground ticket. Give the ready shell one
     * more slice, keeping the bound for CPU-heavy applications. */
    sh = find_shell(tty);
    if (!t->job_live && sh && sh->state == PROC_READY)
        proc_run_tty(tty);
    sh = find_shell(tty);
    if (!t->job_live && !reading_command(sh)) {
        char id[NET_TICKET + 1];
        snprintf(id, sizeof id, "%08x", (unsigned)(0x80000000u | deferred_sequence++));
        capture_foreground(sh, id);
        t->foreground_pgid = sh->waiting_pid;
        if (sh->waiting_pid) t->job_pid = sh->waiting_pid;
        capture_waiting_child(sh);
    }
    if (!t->job_live && needs_encoding(t->out, t->out_len)) {
        /* The command can finish before its parent enters wait. */
        snprintf(t->job, sizeof t->job, "%08x", (unsigned)(0x80000000u | deferred_sequence++));
        t->job_len = t->out_len;
        memcpy(t->job_out, t->out, t->out_len + 1);
        strcpy(reply, TTY_JOB_PREFIX);
        strcat(reply, t->job);
        return;
    }
    if (t->job_live) {
        strcpy(reply, TTY_JOB_PREFIX);
        strcat(reply, t->job);
        return;
    }
    unsigned n = t->out_len;
    if (n >= MSG)
        n = MSG - 1;
    memcpy(reply, t->out, n);
    reply[n] = 0;
}

static const char *proc_state_name(enum proc_state st)
{
    switch (st) {
    case PROC_READY:
        return "ready";
    case PROC_RUNNING:
        return "run";
    case PROC_BLOCKED:
        return "block";
    case PROC_STOPPED: return "stopped";
    case PROC_ZOMBIE:
        return "zombie";
    default:
        return "unused";
    }
}

void proc_shell_cwd(int tty, char *out, unsigned cap)
{
    if (!out || !cap)
        return;
    struct proc *sh = find_shell(tty);
    const char *cwd = sh && sh->cwd[0] ? sh->cwd : "/tmp";
    unsigned n = 0;
    while (n + 1 < cap && cwd[n]) {
        out[n] = cwd[n];
        ++n;
    }
    out[n] = 0;
}

int proc_info_text(int kind, char *out, unsigned cap)
{
    if (!out || cap < 2)
        return -EINVAL_;
    char tmp[512];
    tmp[0] = 0;
    switch (kind) {
    case INFO_VERSION:
#ifdef PIOS_NOR_BOOT
        if (kernel_release) {
            snprintf(tmp,sizeof tmp,"PiOS %u.%u.%u armv5te VITA IV SC6531E",
                     release_major(kernel_release),release_minor(kernel_release),
                     release_patch(kernel_release));
            break;
        }
#endif
        strcpy(tmp, platform == NATIVE_SIM    ? "PiOS 0.1 Linux host build"
                    : platform == UNICORN_ARM ? "PiOS 0.1 ARM926 Unicorn"
                                              : "PiOS 0.1 armv5te VITA IV SC6531E");
        break;
    case INFO_UPTIME:
        snprintf(tmp, sizeof tmp, "%u ms", uptime_ms);
        break;
    case INFO_MEMINFO:
        meminfo(tmp);
        break;
    case INFO_TASKS: {
        unsigned used = (unsigned)snprintf(tmp, sizeof tmp, "TID TASK STATE RUNS");
        for (int i = 0; i < TASK_COUNT && used + 1 < sizeof tmp; ++i) {
            if (!tasks[i].runs && !tasks[i].paused)
                continue;
            snprintf(tmp + used, sizeof tmp - used, "\n%d %s %s %u", i + 1, tasks[i].name,
                     tasks[i].paused ? "stop" : "run", tasks[i].runs);
            used = (unsigned)strlen(tmp);
        }
        break;
    }
    case INFO_NET:
        net_info(tmp);
        break;
    case INFO_KMSG:
        log_read("", tmp);
        break;
    default:
        return -EINVAL_;
    }
    unsigned n = (unsigned)strlen(tmp);
    if (n >= cap)
        n = cap - 1;
    memcpy(out, tmp, n);
    out[n] = 0;
    return (int)n;
}

static int proc_line(char *out, unsigned cap, const struct proc *p)
{
    char pts[15];
    unsigned vt = tty_vt_number(p->tty);
    const char *tty = p->tty == TTY_REMOTE ? "remote" : "-";
    if (vt) {
        snprintf(pts, sizeof pts, "tty%u", vt);
        tty = pts;
    } else if (p->tty >= TTY_FIRST_TAB) {
        snprintf(pts, sizeof pts, "pts%u", (unsigned)p->tty - TTY_REMOTE);
        tty = pts;
    }
    return snprintf(out, cap, "\n%d %d %s %s %u %s", p->pid, p->ppid,
                    proc_state_name(p->state), tty, p->cpu_ticks, p->name);
}

#define PROC_HEADER "PID PPID STATE TTY TICKS NAME"

__attribute__((noinline, used)) void proc_list_text(char *out, unsigned cap)
{
    if (!out || !cap) return;
    int n = snprintf(out, cap, PROC_HEADER);
    for (struct proc *p = procs; p && n > 0 && (unsigned)n < cap; p = p->next) {
        n += proc_line(out + n, cap - (unsigned)n, p);
        if (n < 0 || (unsigned)n >= cap) {
            out[cap - 1] = 0;
            return;
        }
    }
}

static void proc_list_page(char *out, unsigned cap, unsigned offset)
{
    const unsigned trailer = sizeof "\n[offset 4294967295]";
    unsigned used = (unsigned)snprintf(out, cap, PROC_HEADER);
    unsigned n = 0;
    for (struct proc *p = procs; p; p = p->next, ++n) {
        if (n < offset) continue;
        char row[72];
        unsigned size = (unsigned)proc_line(row, sizeof row, p);
        if (size >= sizeof row || used + size + (p->next ? trailer : 1) > cap) {
            if (used < cap) snprintf(out + used, cap - used, "\n[offset %u]", n);
            return;
        }
        memcpy(out + used, row, size + 1);
        used += size;
    }
}
