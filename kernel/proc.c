#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"
#define PIOS_OVERLAY_DRIVER
#include "pios/overlay.h"
#define PIOS_INPUT_DRIVER
#include "pios/input.h"
#ifdef PIOS_PAN
#include "pan.h"
#include "pios/service.h"
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pios.h"
#include "pios/bin.h"
#include "pios/net.h"
#include "pios/fd.h"
#include "drivers/tty/pty.h"
#include "pios/layout.h"
#include "pios/proc.h"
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
/* Only rows that fit in the previous wire reply need a baseline. */
enum { CPU_ROWS = MSG / 8 };
struct cpu_row { int pid; unsigned ms; };
struct cpu_sample {
    unsigned when, total, count;
    int valid;
    struct cpu_row rows[CPU_ROWS];
};
static struct ttybuf *find_tty(int tty);
/* Only terminal sessions admitted by the local console or bridge have
 * device access. A detached ELF cannot acquire it through its environment. */
int tty_device_access(const struct proc *p)
{
    if (!find_tty(p->tty)) return 0;
    int tty = p->tty;
    for (unsigned i = 0; p && i < proc_count; i++) {
        if (p->tty != tty) return 0;
        if (!p->ppid) return p->is_shell;
        p = proc_by_pid(p->ppid);
    }
    return 0;
}

static struct cpu_sample *tty_sample(int tty);
static unsigned resident_pages(const struct proc *p);

static unsigned cpu_now(void) { return platform == VITA_BOARD ? sys_timer_ms() : uptime_ms; }

static void charge_cpu(unsigned now)
{
    if (current) {
        unsigned delta = now - dispatch_ms;
        current->cpu_ms += delta;
        process_ms += delta;
    }
    dispatch_ms = now;
}

static void switch_current(struct proc *next)
{
    charge_cpu(cpu_now());
    current = next;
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
                snprintf(line, stride, "  PID NAME       S CPU");
            break;
        }
        }
    }
    unsigned n = header;
    for (struct proc *p = top_next(NULL); p && n < start + rows; p = top_next(p), ++n) {
        if (n < start) continue;
        char *line = out + (n - start) * stride;
        char name[11], percent[6];
        memset(name, ' ', 10);
        name[10] = 0;
        unsigned len = strlen(p->name);
        memcpy(name, p->name, len < 10 ? len : 10);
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
    int result;
    unsigned session; /* Root shell PID/generation, zero means no private tab. */
    struct cpu_sample sample;
};

struct tab {
    struct tab *next;
    int tty;
    struct ttybuf buf;
};
static struct pty keypad;
static struct ttybuf builtin_ttys[TTY_FIRST_TAB];
static struct tab *tabs;

/* Additional consoles are allocated lazily and survive remote reset. */
struct local_vt { struct ttybuf buf; struct pty keypad; };
static struct local_vt *vts[TTY_VT_COUNT - 1];

__attribute__((noinline, used)) int tty_vt_prepare(unsigned slot)
{
    if (slot >= TTY_VT_COUNT) return -EINVAL_;
    if (!slot) return TTY_LOCAL;
    if (!vts[slot - 1]) {
        struct local_vt *v = malloc(sizeof *v);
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
    for (struct tab *tab = tabs; tab && tab->tty <= tty; tab = tab->next)
        if (tab->tty == tty) return &tab->buf;
    return NULL;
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
    struct proc *p = malloc(sizeof *p);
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
    for (unsigned i = 0; i < TTY_VT_COUNT - 1; i++) {
        free(vts[i]);
        vts[i] = NULL;
    }
    memset(builtin_ttys, 0, sizeof builtin_ttys);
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
enum { SWAPPED = 1, SWAP_RESERVE_PAGES = 8 };

static unsigned resident_pages(const struct proc *p)
{
    unsigned n = 0;
    for (unsigned i = 0; i < p->n_pages; ++i)
        n += (p->user_pages[i] & SWAPPED) == 0;
    return n;
}

static int evict_one(const struct proc *exclude)
{
    if (!swap_is_enabled())
        return 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (struct proc *p = procs; p; p = p->next) {
            if (p == current || p == exclude ||
                p->state != (pass == 0 ? PROC_BLOCKED : PROC_READY))
                continue;
            for (unsigned i = p->n_pages; i > 0; --i) {
                uintptr_t pa = p->user_pages[i - 1];
                if (!pa || (pa & SWAPPED))
                    continue;
                /* The physical alias must see any dirty userspace lines. */
                arch_mmu_flush();
                unsigned h = swap_store((const void *)pa);
                if (!h)
                    continue;
                mmu_unmap_user(p->l2_table, p->user_vas[i - 1]);
                p->user_pages[i - 1] = ((uintptr_t)h << 1) | SWAPPED;
                page_free(pa);
                return 1;
            }
        }
    }
    return 0;
}

static uintptr_t proc_alloc_page(const struct proc *exclude)
{
    if (swap_is_enabled() && page_free_count() <= SWAP_RESERVE_PAGES)
        evict_one(exclude);
    return page_alloc();
}

static int page_in(struct proc *p, unsigned i, int reclaim)
{
    uintptr_t tag = p->user_pages[i];
    if (!(tag & SWAPPED))
        return 0;
    uintptr_t pa = page_alloc();
    if (!pa && reclaim && evict_one(p))
        pa = page_alloc();
    if (!pa)
        return -ENOMEM_;
    unsigned h = (unsigned)(tag >> 1);
    int rc = swap_load(h, (void *)pa);
    if (rc < 0 || mmu_map_user(p->l2_table, p->user_vas[i], pa, p->user_prot[i]) < 0) {
        page_free(pa);
        return rc < 0 ? rc : -EFAULT_;
    }
    p->user_pages[i] = pa;
    swap_drop(h);
    arch_mmu_flush();
    return 0;
}

static int proc_swapoff(void)
{
    unsigned n = 0;
    for (struct proc *p = procs; p; p = p->next)
        for (unsigned i = 0; i < p->n_pages; ++i)
            n += (p->user_pages[i] & SWAPPED) != 0;
    if (n > page_free_count())
        return -ENOMEM_;
    for (struct proc *p = procs; p; p = p->next) {
        for (unsigned i = 0; i < p->n_pages; ++i) {
            int rc = page_in(p, i, 0);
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
            if (p->user_vas[i] == page) {
                if ((write && !p->user_prot[i]) || page_in(p, i, 1) < 0)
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
        uintptr_t pa = p->user_pages[i];
        if (pa & SWAPPED) swap_drop((unsigned)(pa >> 1));
        else page_free(pa);
    }
    p->n_pages = 0;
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
    /* A nested foreground is not detached. Walk iteratively now that the
     * number of processes is bounded by memory rather than a tiny table. */
    if (p && p->is_shell && p->tty >= 0) {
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
                if (!q->sig_handler[SIGHUP]) terminate_one(q, 128 + SIGHUP);
                else {
                    proc_kill(q->pid, SIGHUP);
                    if (q->state == PROC_STOPPED) proc_kill(q->pid, SIGCONT);
                }
            }
        }
    }
    struct proc *child = terminate_one(p, status);
    while (child) {
        struct proc *next = terminate_one(child, 128 + SIGINT);
        proc_reap(child);
        child = next;
    }
    proc_wake_blocked();
}

void proc_wake_blocked(void)
{
    for (struct proc *p = procs; p; p = p->next)
        if (p->state == PROC_BLOCKED) p->state = PROC_READY;
}

static int waiting_input(struct proc *p)
{
    unsigned fd = p->tf->r[0];
    return p->blocked && p->tf->r[7] == SYS_READ && fd < MAX_FDS &&
           p->fds[fd].type == FD_INPUT;
}

static int waiting_fb(const struct proc *p)
{
    unsigned fd = p->tf->r[0];
    return p->blocked && p->tf->r[7] == SYS_IOCTL &&
           p->tf->r[1] == FBIO_WAIT_WRITABLE && fd < MAX_FDS &&
           p->fds[fd].type == FD_FB;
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
    if (waiting_input(p) || (waiting_fb(p) && (p->tf->r[2] & FB_WAIT_INPUT) &&
                            input_keys_pending()))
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
};

struct elf_image {
    uintptr_t l2;
    uintptr_t pages[MAX_USER_PAGES];
    uint32_t vas[MAX_USER_PAGES];
    uint8_t prot[MAX_USER_PAGES];
    unsigned n_pages;
    uint32_t entry;
};

static struct elf_image load_tmp;
static struct elf_phdr load_phdrs[16];
static FIL elf_file;

/* SVC handling and the ELF loader are serialized. Copy caller data before
 * changing its address space; the new image receives its own copy. */
static struct startup_args {
    unsigned argc, used;
    uint16_t offset[PROC_ARGC];
    char text[PROC_ARG_BYTES];
    unsigned envc, env_used;
    char env[PROC_ENV_BYTES];
} startup;

static int prepare_args(const char *name, uint32_t argc, uint32_t va)
{
    startup.envc = startup.env_used = 0;
    startup.argc = startup.used = 0;
    if (!argc && !va) {
        size_t len = strlen(name) + 1;
        if (len > PROC_PATH) return -ENAMETOOLONG_;
        memcpy(startup.text, name, len);
        startup.offset[0] = 0;
        startup.argc = 1;
        startup.used = (unsigned)len;
        return 0;
    }
    if (argc > PROC_ARGC) return -E2BIG_;
    if (!argc || !va || (va & 3u)) return -EINVAL_;
    uint32_t v[PROC_ARGC + 1];
    int rc = copy_from_user(current, va, v, (argc + 1) * sizeof *v);
    if (rc) return rc;
    if (v[argc]) return -EINVAL_;
    for (unsigned i = 0; i < argc; ++i) {
        unsigned cap = PROC_ARG_BYTES - startup.used;
        if (!cap) return -E2BIG_;
        startup.offset[i] = (uint16_t)startup.used;
        rc = copy_string_from_user(current, v[i], startup.text + startup.used,
                                   cap < PROC_PATH ? cap : PROC_PATH);
        if (rc) return rc == -ENAMETOOLONG_ && cap < PROC_PATH ? -E2BIG_ : rc;
        startup.used += (unsigned)strlen(startup.text + startup.used) + 1;
    }
    startup.argc = (unsigned)argc;
    return 0;
}

static int prepare_env(uint32_t va)
{
    if (!va) return 0;
    if ((va & 3) || va > UINT32_MAX - 4 * PROC_ENVC) return -EINVAL_;
    for (;;) {
        uint32_t ptr;
        int rc = copy_from_user(current, va + 4 * startup.envc, &ptr, 4);
        if (rc || !ptr) return rc;
        if (startup.envc == PROC_ENVC || startup.env_used == PROC_ENV_BYTES) return -E2BIG_;
        char *dst = startup.env + startup.env_used;
        rc = copy_string_from_user(current, ptr, dst, PROC_ENV_BYTES - startup.env_used);
        if (rc) return rc == -ENAMETOOLONG_ ? -E2BIG_ : rc;
        startup.env_used += strlen(dst) + 1;
        startup.envc++;
    }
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

static int image_page(struct elf_image *img, uint32_t va, int writeable, int is_stack)
{
    uint32_t page_va = va & ~(uint32_t)(PAGE_SIZE - 1u);
    for (unsigned i = 0; i < img->n_pages; ++i) {
        if (img->vas[i] == page_va) {
            if (is_stack)
                return -EINVAL_;
            if (writeable && !img->prot[i]) {
                if (mmu_map_user(img->l2, page_va, img->pages[i], 1) < 0)
                    return -ENOMEM_;
                img->prot[i] = 1;
            }
            return 0;
        }
    }
    if (img->n_pages >= MAX_USER_PAGES)
        return -ENOMEM_;
    uintptr_t pa = proc_alloc_page(NULL);
    if (!pa)
        return -ENOMEM_;
    if (mmu_map_user(img->l2, page_va, pa, writeable) < 0) {
        page_free(pa);
        return -EINVAL_;
    }
    img->pages[img->n_pages] = pa;
    img->vas[img->n_pages] = page_va;
    img->prot[img->n_pages] = writeable ? 1 : 0;
    img->n_pages++;
    return 0;
}

static int image_find(struct elf_image *img, uint32_t va)
{
    uint32_t page_va = va & ~(uint32_t)(PAGE_SIZE - 1u);
    for (unsigned i = 0; i < img->n_pages; ++i)
        if (img->vas[i] == page_va)
            return (int)i;
    return -1;
}

static void image_free(struct elf_image *img)
{
    for (unsigned i = 0; i < img->n_pages; ++i)
        page_free(img->pages[i]);
    mmu_l2_free(img->l2);
    memset(img, 0, sizeof *img);
}

static int elf_load(struct elf_reader *src, unsigned stack_pages, struct elf_image *img)
{
    struct elf_hdr eh;
    memset(img, 0, sizeof *img);
    if (stack_pages < 1 || stack_pages > 8)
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
    img->l2 = proc_alloc_page(NULL);
    if (!img->l2)
        return -ENOMEM_;
    unsigned max_code = MAX_USER_PAGES - stack_pages;
    int executable_entry = 0;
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
        uint32_t first = ph->vaddr & ~(uint32_t)(PAGE_SIZE - 1u);
        uint32_t last = (ph->vaddr + ph->memsz - 1u) & ~(uint32_t)(PAGE_SIZE - 1u);
        int write = (ph->flags & PF_W_) != 0;
        for (uint32_t page = first;; page += PAGE_SIZE) {
            if (img->n_pages >= max_code &&
                image_find(img, page) < 0)
                goto invalid;
            rc = image_page(img, page, write, 0);
            if (rc) {
                image_free(img);
                return rc;
            }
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
            rc = elf_read(src, ph->offset + done,
                          (void *)(img->pages[idx] + off), chunk);
            if (rc) {
                image_free(img);
                return rc;
            }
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
            memset((void *)(img->pages[idx] + off), 0, chunk);
            zero += chunk;
        }
    }
    uint32_t stack_base = USER_BASE + USER_SPAN - stack_pages * PAGE_SIZE;
    for (unsigned i = 0; i < stack_pages; ++i) {
        rc = image_page(img, stack_base + i * PAGE_SIZE, 1, 1);
        if (rc) {
            image_free(img);
            return rc;
        }
    }
    if (!executable_entry || eh.entry < USER_BASE || eh.entry >= USER_BASE + USER_SPAN ||
        image_find(img, eh.entry & ~1u) < 0) {
        image_free(img);
        return -EINVAL_;
    }
    img->entry = eh.entry;
    return 0;

invalid:
    image_free(img);
    return -EINVAL_;
}

/* Top stack page is allocated last by elf_load and must be writable.
 * The argc/argv convention is AAPCS r0/r1; older images ignore them. */
static void elf_enter(struct trapframe *tf, const struct elf_image *img,
                      const struct startup_args *args)
{
    uint32_t top = USER_BASE + USER_SPAN;
    memset(tf, 0, sizeof *tf);
    tf->sp_usr = top;
    tf->pc = img->entry & ~1u;
    tf->cpsr = (img->entry & 1u) ? 0x30u : 0x10u;
    if (!args) return;
    uintptr_t page = img->pages[img->n_pages - 1];
    uint32_t env = top - args->env_used;
    uint32_t text = env - args->used;
    uint32_t vector = (text - (args->argc + args->envc + 2) * 4u) & ~7u;
    uint32_t *dst = (uint32_t *)(page + vector - (top - PAGE_SIZE));
    memcpy((void *)(page + PAGE_SIZE - args->env_used), args->env, args->env_used);
    memcpy((void *)(page + PAGE_SIZE - args->env_used - args->used), args->text, args->used);
    for (unsigned i = 0; i < args->argc; ++i)
        dst[i] = text + args->offset[i];
    dst[args->argc] = 0;
    tf->r[0] = args->argc;
    tf->r[1] = vector;
    tf->r[2] = vector + 4 * (args->argc + 1);
    dst += args->argc + 1;
    unsigned off = 0;
    for (unsigned i = 0; i < args->envc; ++i) {
        dst[i] = env + off;
        off += strlen(args->env + off) + 1;
    }
    dst[args->envc] = 0;
    tf->sp_usr = vector;
}

static void name_copy(char *dst, const char *src)
{
    unsigned i = 0;
    if (src)
        for (; i + 1 < PROC_NAME && src[i]; ++i)
            dst[i] = src[i];
    dst[i] = 0;
}

static int spawn_image(struct elf_image *img, int tty, int ppid, const char *name, int is_shell,
                       struct proc *parent, const struct startup_args *args)
{
    struct proc *p = proc_alloc();
    if (!p) {
        image_free(img);
        return -ENOMEM_;
    }
    uintptr_t kstack = proc_alloc_page(NULL);
    if (!kstack) {
        image_free(img);
        free(p);
        return -ENOMEM_;
    }
    p->kstack = kstack;
    p->l2_table = img->l2;
    p->n_pages = img->n_pages;
    memcpy(p->user_pages, img->pages, p->n_pages * sizeof p->user_pages[0]);
    memcpy(p->user_vas, img->vas, p->n_pages * sizeof p->user_vas[0]);
    memcpy(p->user_prot, img->prot, p->n_pages * sizeof p->user_prot[0]);
    p->pid = next_pid++;
    p->ppid = ppid;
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
    p->tf = (struct trapframe *)(p->kstack + PAGE_SIZE - sizeof *p->tf);
    elf_enter(p->tf, img, args);
    img->l2 = 0;
    img->n_pages = 0;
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

static int load_elf_path(const char *cwd, const char *path, unsigned stack_pages)
{
    char rooted[PATH_CAP], native[PATH_CAP];
    if (!path || !*path || !vfs_canon(cwd, path, rooted)) return -EINVAL_;
    if (bin_path(rooted)) {
        struct bin_image *file = bin_lookup(rooted);
        if (!file) return !strcmp(rooted, "/bin") ? -EISDIR_ : -ENOENT_;
        struct elf_reader reader = {.bin = file, .file_len = file->size};
        return elf_load(&reader, stack_pages, &load_tmp);
    }
    int rc = vfs_lookup(cwd, path, rooted, native);
    if (rc) return rc;
    fs_init();
    memset(&elf_file, 0, sizeof elf_file);
    FRESULT fr = f_open(&elf_file, native, FA_READ);
    if (fr) return fs_errno(fr);
    struct elf_reader reader = {.file = &elf_file, .file_len = (unsigned)f_size(&elf_file)};
    rc = elf_load(&reader, stack_pages, &load_tmp);
    f_close(&elf_file);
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
    int rc = load_elf_path(cwd, path, stack_pages);
    if (rc) return rc;
    return spawn_image(&load_tmp, tty, ppid, base_name(path), 0, parent, args);
}

__attribute__((noinline, used)) int proc_spawn_path(const char *path, unsigned stack_pages,
                                                    int tty, int ppid)
{
    if (!path) return -EINVAL_;
    int rc = prepare_args(base_name(path), 0, 0);
    return rc ? rc : spawn_elf_path("/tmp", path, stack_pages, tty, ppid, NULL, &startup);
}

static int exec_elf_path(struct proc *p, const char *path)
{
    int rc = load_elf_path(p->cwd, path, 2);
    if (rc) return rc;
    mmu_switch_user(0);
    free_user_pages(p);
    p->l2_table = load_tmp.l2;
    p->n_pages = load_tmp.n_pages;
    memcpy(p->user_pages, load_tmp.pages, p->n_pages * sizeof p->user_pages[0]);
    memcpy(p->user_vas, load_tmp.vas, p->n_pages * sizeof p->user_vas[0]);
    memcpy(p->user_prot, load_tmp.prot, p->n_pages * sizeof p->user_prot[0]);
    name_copy(p->name, base_name(path));
    elf_enter(p->tf, &load_tmp, &startup);
    load_tmp.l2 = 0;
    load_tmp.n_pages = 0;
    p->sig_pending = 0;
    p->blocked = p->waiting_ticket[0] = 0;
    p->waiting_pid = 0;
    for (unsigned i = 1; i < NSIG; i++)
        if (p->sig_handler[i] != 1) p->sig_handler[i] = 0;
    memset(p->sig_restorer, 0, sizeof p->sig_restorer);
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
    unsigned code_pages = (code_size + PAGE_SIZE - 1u) / PAGE_SIZE;
    if (code_pages + stack_pages > MAX_USER_PAGES)
        return -1;
    struct proc *p = proc_alloc();
    if (!p)
        return -1;
    p->kstack = proc_alloc_page(NULL);
    p->l2_table = proc_alloc_page(NULL);
    if (!p->kstack || !p->l2_table) {
        if (p->kstack)
            page_free(p->kstack);
        mmu_l2_free(p->l2_table);
        free(p);
        return -1;
    }
    const uint8_t *src = (const uint8_t *)code;
    for (unsigned i = 0; i < code_pages; ++i) {
        uintptr_t pa = proc_alloc_page(NULL);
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
        p->user_pages[p->n_pages] = pa;
        p->user_vas[p->n_pages] = va;
        p->user_prot[p->n_pages] = 0;
        ++p->n_pages;
    }
    uint32_t stack_base = USER_BASE + USER_SPAN - stack_pages * PAGE_SIZE;
    for (unsigned i = 0; i < stack_pages; ++i) {
        uintptr_t pa = proc_alloc_page(NULL);
        uint32_t va = stack_base + i * PAGE_SIZE;
        if (!pa || mmu_map_user(p->l2_table, va, pa, 1) < 0) {
            if (pa)
                page_free(pa);
            goto fail;
        }
        p->user_pages[p->n_pages] = pa;
        p->user_vas[p->n_pages] = va;
        p->user_prot[p->n_pages] = 1;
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
        if (p->state == PROC_STOPPED) p->state = PROC_READY;
        if (sig == SIGCONT && !p->sig_handler[sig]) return 0;
    }
    if (sig == SIGSTOP || ((sig == SIGTSTP || sig == SIGTTIN) && !p->sig_handler[sig])) {
        struct ttybuf *screen_tty = find_tty(p->tty);
        if (screen_tty && screen_tty->pty) pty_leave_alt(screen_tty->pty, p->pid);
        p->state = PROC_STOPPED;
        struct proc *parent = proc_by_pid(p->ppid);
        if (parent) {
            parent->sig_pending |= 1u << SIGCHLD;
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

static void deliver_signals(struct proc *p)
{
    if (!p || !p->tf)
        return;
    while (p->sig_pending && p->state != PROC_ZOMBIE) {
        int sig = 0;
        for (int s = 1; s < NSIG; ++s) {
            if (p->sig_pending & (1u << s)) {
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
                proc_terminate(p, 128 + SIGSEGV);
                return;
            }
            struct sigframe *frame = (struct sigframe *)(uintptr_t)sp;
            memcpy(&frame->tf, p->tf, sizeof *p->tf);
            p->tf->sp_usr = sp;
            p->tf->r[0] = (uint32_t)sig;
            p->tf->lr_usr = p->sig_restorer[sig];
            uint32_t handler = (uint32_t)p->sig_handler[sig];
            p->tf->pc = handler & ~1u;
            if (handler & 1u)
                p->tf->cpsr |= 0x20u;
            else
                p->tf->cpsr &= ~0x20u;
            return;
        }
        if (sig != SIGCHLD)
            proc_terminate(p, 128 + sig);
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
        op != BT_OP_HWREGS && !tty_vt_number(p->tty))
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
    if (op != BT_OP_STATUS && !tty_vt_number(p->tty))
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

static int wait_user(struct proc *p, int pid, uint32_t status_va)
{
    struct proc *child = NULL;
    for (struct proc *c = procs; c; c = c->next) {
        if (c->ppid != p->pid)
            continue;
        if (pid > 0 && c->pid != pid)
            continue;
        child = c;
        break;
    }
    if (!child)
        return -ECHILD_;
    int state = p->is_shell ? group_state(child) : (int)child->state;
    if (state == PROC_STOPPED && p->is_shell) {
        int status = -SIGTSTP;
        if (status_va && copy_to_user(p, status_va, &status, 4)) return -EFAULT_;
        return child->pid;
    }
    if (state != PROC_ZOMBIE) {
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
    case TIOCGOPENLINE: {
        if (t->pty) return t->pty->line_open;
        if (!tty_vt_number(current->tty)) return -25;
        unsigned len = t->job_live ? t->job_len : t->out_len;
        const char *text = t->job_live ? t->job_out : t->out;
        return len && text[len-1] != '\n' && text[len-1] != '\r';
    }
    case TIOCSETLOCALPROMPT: {
        if (!tty_vt_number(current->tty) || !current->is_shell || current->ppid)
            return -EPERM_;
        struct local_prompt prompt;
        if (copy_from_user(current, va, &prompt, sizeof prompt)) return -EFAULT_;
        if (!memchr(prompt.directory, 0, sizeof prompt.directory) || prompt.error_marker > 1)
            return -EINVAL_;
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
        /* Byte plus one, zero at timeout. Keep the same deadline across
         * keys so input cannot indefinitely defer a visual update. */
        if (!t->pty || p->alt_owner != current->pid || p->foreground != current->pgid) {
            current->sleeping = 0;
            return -EINTR_;
        }
        if (!current->sleeping) {
            if (va > 0x7fffffffu) return -EINVAL_;
            current->wake_ms = uptime_ms + va;
            current->sleeping = 1;
        }
        if ((int32_t)(uptime_ms - current->wake_ms) >= 0) {
            current->sleeping = 0;
            return 0;
        }
        unsigned char key;
        int n = pty_slave_read(p, &key, 1);
        return n == 1 ? (int)key + 1 : -EAGAIN_;
    }
    case TIOCGPGRP: return copy_to_user(current, va, &p->foreground, sizeof(int));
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

static void handle_syscall(struct trapframe *tf)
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
        /* Anonymous, zero-filled process page. Fork, swap, exec and exit
         * use the same page table and lifetime as writable ELF pages. */
        tf->r[0] = (uint32_t)-ENOMEM_;
        unsigned i = current->n_pages;
        if (i >= MAX_USER_PAGES || page_free_count() <= 8) break;
        for (uint32_t va = USER_BASE + PAGE_SIZE; va < USER_BASE + USER_SPAN; va += PAGE_SIZE) {
            unsigned j = 0;
            while (j < i && current->user_vas[j] != va) j++;
            if (j != i) continue;
            uintptr_t pa = page_alloc();
            if (!pa) break;
            if (mmu_map_user(current->l2_table, va, pa, 1) < 0) {
                page_free(pa);
                break;
            }
            current->user_pages[i] = pa;
            current->user_vas[i] = va;
            current->user_prot[i] = 1;
            current->n_pages++;
            arch_mmu_flush();
            tf->r[0] = va;
            break;
        }
        break;
    }
    case SYS_GETPID:
        tf->r[0] = (uint32_t)current->pid;
        break;
    case SYS_WRITE: {
        int fd = (int)tf->r[0];
        uint32_t buf = tf->r[1], len = tf->r[2];
        if (len && !user_range_ok(current, buf, len, 0)) {
            tf->r[0] = (uint32_t)-EFAULT_;
            break;
        }
        int is_pipe = fd >= 0 && fd < MAX_FDS && current->fds[fd].type == FD_PIPE;
        unsigned sent = current->tty_written;
        long rc = fd_write(current, fd, (const void *)(uintptr_t)(buf + sent), len - sent);
        if (fd >= 0 && fd < MAX_FDS && current->fds[fd].type == FD_CONSOLE) {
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
        if (rc == -EAGAIN_) {
            block_current();
            return;
        }
        if (is_pipe && rc == -EPIPE_) proc_kill(current->pid, SIGPIPE);
        if (is_pipe && rc >= 0)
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
        long rc = fd_read(current, fd, (void *)(uintptr_t)buf, len);
        if (current->state == PROC_STOPPED) return;
        if (rc == -EAGAIN_) {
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
        if (fd < MAX_FDS && op == INPUTIO_POLL && current->fds[fd].type == FD_INPUT) {
            struct input_poll poll = {.now_ms = cpu_now()};
            if (!user_range_ok(current, arg, sizeof poll, 1)) {
                tf->r[0] = -EFAULT_;
                break;
            }
            int rc = input_read(&poll.event, sizeof poll.event);
            if (rc == -EAGAIN_) rc = 0;
            else if (rc == sizeof poll.event) rc = 1;
            if (rc >= 0 && copy_to_user(current, arg, &poll, sizeof poll)) rc = -EFAULT_;
            tf->r[0] = rc;
            break;
        }
        if (fd < MAX_FDS && op == FBIO_WAIT_WRITABLE && current->fds[fd].type == FD_FB) {
            int ready = fb_writable() ? FB_READY_WRITE : 0;
            if ((arg & FB_WAIT_INPUT) && input_owner == current->pid && input_keys_pending())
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
        if (fd < MAX_FDS && op == FBIO_IMMEDIATE && current->fds[fd].type == FD_FB) {
            if (arg <= 1) fb_set_immediate(arg);
            tf->r[0] = arg <= 1 ? 0 : -EINVAL_;
            break;
        }
        int rc = terminal_ioctl(fd, op, arg);
        if (rc == -EAGAIN_) { block_current(); return; }
        tf->r[0] = rc;
        break;
    }
    case SYS_SLEEP_MS:
        if (!current->sleeping) {
            if (tf->r[0] > 0x7fffffff) { tf->r[0] = -EINVAL_; break; }
            current->wake_ms = uptime_ms + tf->r[0];
            current->sleeping = 1;
        }
        if ((int32_t)(uptime_ms - current->wake_ms) < 0) { block_current(); return; }
        current->sleeping = tf->r[0] = 0;
        break;
    case SYS_ISATTY:
        tf->r[0] = tf->r[0] < MAX_FDS && current->fds[tf->r[0]].type == FD_CONSOLE;
        break;
    case SYS_JOBCTL:
        tf->r[0] = job_control(tf->r[0], tf->r[1], tf->r[2]);
        break;
    case SYS_DUP:
        tf->r[0] = fd_dup(current, tf->r[0], tf->r[1]);
        break;
    case SYS_OPEN: {
        char path[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
        if (!rc)
            rc = fd_open(current, path, (int)tf->r[1]);
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_CLOSE:
        tf->r[0] = (uint32_t)fd_close(current, (int)tf->r[0]);
        proc_wake_blocked();
        break;
    case SYS_FDTYPE:
        tf->r[0] = tf->r[0] < MAX_FDS ? current->fds[tf->r[0]].type : FD_NONE;
        break;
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
    case SYS_SPAWNVE:
    case SYS_SPAWN: {
        char path[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
        if (!rc)
            rc = prepare_args(base_name(path), tf->r[1], tf->r[2]);
        if (!rc && (num == SYS_SPAWNVE || num == SYS_EXECVE))
            rc = prepare_env(tf->r[3]);
        if (!rc)
            rc = spawn_elf_path(current->cwd, path, 2, current->tty, current->pid, current, &startup);
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_WAIT: {
        current->waiting_pid = 0;
        int rc = wait_user(current, (int)tf->r[0], tf->r[1]);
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
            if (!rc)
                break;
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_KILL:
        tf->r[0] = (uint32_t)proc_kill((int)tf->r[0], (int)tf->r[1]);
        break;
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
        tf->r[0] = 0;
        break;
    }
    case SYS_SIGRETURN: {
        uint32_t sp = tf->sp_usr;
        struct trapframe saved;
        if (copy_from_user(current, sp, &saved, sizeof saved)) {
            proc_terminate(current, 128 + SIGSEGV);
            break;
        }
        saved.cpsr = (saved.cpsr & 0xf0000020u) | 0x10u;
        memcpy(tf, &saved, sizeof *tf);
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
    case SYS_GETPGRP:
        tf->r[0] = current->pgid;
        break;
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
    case SYS_LIGHT: {
        unsigned n = tf->r[0];
        int rc = 0;
        if (platform == NATIVE_SIM)
            rc = -ENODEV_;
        else if (!n || n > 100)
            rc = -EINVAL_;
        else
            brightness(light = n);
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
        if (!rc && op != SERVICE_LIST && op != SERVICE_STATUS && !tty_vt_number(current->tty))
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
    case SYS_SHUTDOWN:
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
        if (tf->r[2] > 2)
            tf->r[0] = (uint32_t)-EINVAL_;
        else {
            disk_report(out, tf->r[2]);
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
    case SYS_DISPLAY_CAPTURE: {
        unsigned address = tf->r[0];
        int rc;
        if (tf->r[1] != FB_BYTES || tf->r[2])
            rc = -EINVAL_;
        else if (!tty_device_access(current))
            rc = -EPERM_;
        else if (!user_range_ok(current, address, FB_BYTES, 1))
            rc = -EFAULT_;
        else
            rc = display_capture((uint8_t *)(uintptr_t)address);
        tf->r[0] = rc;
        break;
    }
    case SYS_DISPLAY_MODE:
        tf->r[0] = tty_device_access(current) ? display_mode(tf->r[0]) : -EPERM_;
        break;
    case SYS_DISPLAY_STATS: {
        union {
            struct display_status status;
            struct display_timing timing;
            struct display_traffic traffic;
        } state;
        unsigned op = tf->r[0], len = tf->r[2];
        int timing = op == DISPLAY_STATS_TIMING;
        int rc = -EINVAL_;
        int traffic = op == DISPLAY_STATS_TRAFFIC;
        if ((op == DISPLAY_STATS_STATUS || timing || traffic) &&
            len == (traffic ? sizeof state.traffic : timing ? sizeof state.timing : sizeof state.status)) {
            if (!tty_device_access(current))
                rc = -EPERM_;
            else if (!user_range_ok(current, tf->r[1], len, 1))
                rc = -EFAULT_;
            else {
                if (traffic) display_traffic_read(&state.traffic);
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
    case SYS_FSLOG:
        fs_log(tf->r[0], (int)tf->r[1]);
        tf->r[0] = 0;
        break;
    case SYS_TTY:
        tf->r[0] = (uint32_t)current->tty;
        break;
    default:
        tf->r[0] = (uint32_t)-ENOSYS_;
        break;
    }
}

static int resume_proc(struct proc *p)
{
    uint32_t caught = p->sig_pending & ~(1u << SIGCHLD);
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
static uint32_t ssh_work_stack[8192 / 4] __attribute__((aligned(8)));
static uint32_t ssh_trap_stack[4096 / 4] __attribute__((aligned(8)));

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
    struct trapframe *tf = (void *)((char *)(ssh_trap_stack + 1024) - 80);
    if (run) {
        memset(tf, 0, 80);
        ssh_complete = 0;
        tf->r[0] = (uintptr_t)run;
        tf->r[1] = (uintptr_t)arg;
        tf->pc = (uintptr_t)ssh_worker_entry & ~1u;
        tf->sp_usr = (uintptr_t)(ssh_work_stack + 2048);
        tf->cpsr = 0x5fu | (((uintptr_t)ssh_worker_entry & 1u) << 5);
    }
    /* Batch a few timer periods per SSH turn instead of bouncing through
     * MMU/user setup after every tick. Keep the tighter budget while a game
     * owns the LCD; even the idle budget still returns to the board loop. */
    ssh_started = cpu_now();
    ssh_budget_ms = fb_owner ? 8u : 12u;
    ssh_running = 1;
    arch_sched_enter(tf);
    ssh_running = 0;
    if (ssh_complete) {
        /* Wipe saved registers and stack contents before any other client
         * can reuse these two dedicated stacks. */
        volatile unsigned *work = ssh_work_stack, *saved = ssh_trap_stack;
        for (unsigned i = 0; i < 2048; i++) work[i] = 0;
        for (unsigned i = 0; i < 1024; i++) saved[i] = 0;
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
    /* Acknowledge before handling either user or privileged service IRQs.
     * Shared display buffers are never touched here. */
    int io_done = tf->kind == TRAP_IRQ && display_irq();
#ifdef PIOS_PAN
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
    current->tf = tf;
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
        if (tf->kind != TRAP_UND && swap_is_enabled()) {
            uint32_t va = (tf->kind == TRAP_PABT ? tf->pc : tf->far) & ~(uint32_t)(PAGE_SIZE - 1u);
            /* ARM926 small-page translation faults have status 7. A real
             * permission/alignment/external abort still takes SIGSEGV. */
            if ((tf->fsr & 15u) == 7u) {
                for (unsigned i = 0; i < current->n_pages; ++i) {
                    if (current->user_vas[i] == va && (current->user_pages[i] & SWAPPED)) {
                        int rc = page_in(current, i, 1);
                        if (!rc) return tf;
                        klog("swap", "page-in", errno_text(rc));
                        break;
                    }
                }
            }
        }
        char detail[64];
        snprintf(detail, sizeof detail, "pid=%d trap=%u pc=%x fsr=%x far=%x",
                 current->pid, tf->kind, tf->pc, tf->fsr, tf->far);
        klog("proc", "fault", detail);
        current->sig_pending |= 1u << (tf->kind == TRAP_UND ? SIGILL : SIGSEGV);
        break;
    }

    for (;;) {
        if (current && current->state == PROC_RUNNING && resume_proc(current))
            return current->tf;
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
    reap_orphans();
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
    if (t->pty) return pty_slave_write(t->pty, buf, len);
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
        if (sh->tf->r[7] != SYS_WAIT) return 0;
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
        if (p->is_shell && p->state == PROC_ZOMBIE) proc_reap(p);
        p = next;
    }
}

static int spawn_shell(int tty, const char *command)
{
    if (command && strlen(command) >= PROC_ARG_BYTES - 6) return -E2BIG_;
    if (!sh_elf_len)
        return -ENOENT_;
    reap_shell_zombies();
    int rc = load_elf_path("/", "/bin/sh", 2);
    if (rc)
        return rc;
    int login = tty >= TTY_FIRST_TAB && !tty_vt_number(tty);
#ifndef PIOS_PAN
    login = login && direct_login();
#endif
    int local = tty_vt_number(tty) != 0;
    prepare_args((login || local) && !command ? "-sh" : "sh", 0, 0);
    if (command) {
        startup.offset[1] = startup.used;
        memcpy(startup.text + startup.used, "-c", 3);
        startup.used += 3;
        startup.offset[2] = startup.used;
        strcpy(startup.text + startup.used, command);
        startup.used += strlen(command) + 1;
        startup.argc = 3;
    }
    strcpy(startup.env, "PATH=/bin");
    startup.env_used = sizeof "PATH=/bin";
    startup.envc = 1;
    if (local) {
        strcpy(startup.env + startup.env_used, "DISPLAY=:0");
        startup.env_used += sizeof "DISPLAY=:0";
        startup.envc++;
    }
    if (login || local) {
        static const char env[] = "HOME=/root\0USER=root\0LOGNAME=root";
        memcpy(startup.env + startup.env_used, env, sizeof env);
        startup.env_used += sizeof env;
        startup.envc += 3;
    }
    int pid = spawn_image(&load_tmp, tty, 0, "sh", 1, NULL, &startup);
    if (pid > 0 && (login || local)) {
        struct proc *sh = proc_by_pid(pid);
        /* Keep the actual, usable /tmp cwd if the SD home cannot be opened.
         * HOME describes the account, not whichever directory was available. */
        if (vfs_chdir(sh, "/root") == -ENOENT_ && !sd_create_root_home())
            (void)vfs_chdir(sh, "/root");
    }
    return pid;
}

int tty_vt_login(int tty)
{
    if (!tty_vt_number(tty) || !find_tty(tty)) return -EINVAL_;
    return find_shell(tty) ? 0 : spawn_shell(tty, NULL);
}

/* Only called in the outer cooperative loop, never from a trap or an IRQ.
 * No child can escape its terminal: fork/spawn/exec preserve the tty. */
void tty_session_close(int tty)
{
    struct tab **link = &tabs;
    while (*link && (*link)->tty < tty) link = &(*link)->next;
    if (!*link || (*link)->tty != tty) return;
    struct tab *tab = *link;
    struct proc *sh = find_shell(tty);
    if (sh) proc_terminate(sh, 128 + SIGHUP);
    reap_orphans();
    /* Terminating a parent may reap children, so restart the walk. */
    for (;;) {
        struct proc *p = procs;
        while (p && p->tty != tty) p = p->next;
        if (!p) break;
        proc_terminate(p, 128 + SIGTERM);
        proc_reap(p);
    }
    *link = tab->next;
    free(tab->buf.pty);
    free(tab);
}

void tty_sessions_reset(void)
{
    while (tabs) tty_session_close(tabs->tty);
}

int tty_session_open(void) { return tty_session_exec(NULL, NULL); }

int tty_session_result(int tty)
{
    struct ttybuf *t = find_tty(tty);
    return t ? t->result : 255;
}

int tty_session_exec(const char *command, struct pfd *peer)
{
    /* Preserve enough user pages to run a normal command after saturation. */
    enum { COMMAND_RESERVE = 8 };
    if (page_free_count() <= COMMAND_RESERVE) return -ENOMEM_;
    struct tab **link = &tabs;
    int tty = TTY_FIRST_TAB;
    while (*link && (*link)->tty == tty) {
        if (tty == TTY_VT_BASE - 1) return -ENOSPC_;
        ++tty;
        link = &(*link)->next;
    }
    struct tab *tab = malloc(sizeof *tab);
    if (!tab) return -ENOMEM_;
    memset(tab, 0, sizeof *tab);
    int pid = spawn_shell(tty, command);
    if (pid < 0) {
        free(tab);
        return pid;
    }
    if (page_free_count() < COMMAND_RESERVE) {
        struct proc *p = proc_by_pid(pid);
        proc_terminate(p, 128 + SIGTERM);
        proc_reap(p);
        free(tab);
        return -ENOMEM_;
    }
    tab->tty = tty;
    tab->buf.result = -1;
    tab->buf.session = (unsigned)pid;
    tab->next = *link;
    *link = tab;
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
        if (tab->buf.session == id) return tab->tty;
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
    struct ttybuf *t = find_tty(tty);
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
            t->pty = malloc(sizeof *t->pty);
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

/* Native byte interface. Only the legacy command transport needs hex. */
int tty_master_io(int tty, const uint8_t *input, unsigned *len, uint8_t *data,
                  unsigned capacity, int *closed)
{
    struct ttybuf *t = find_tty(tty);
    if (!t || !t->session || !t->pty) return -EINVAL_;
    struct pty *p = t->pty;
    struct proc *sh = find_shell(tty);
    unsigned consumed = 0;
    while (sh && consumed < *len) {
        int sig;
        unsigned char byte = input[consumed];
        if (!pty_receive(p, byte, &sig)) break;
        consumed++;
        if (sig && p->foreground != p->session) signal_group(tty, p->foreground, sig);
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
    /* On PAN, output polling must not grant each SSH terminal another
     * CPU slice. The scheduler runs ready producers fairly across sessions.
     * Dispatch fresh input immediately for the cooked-mode handoff above. */
#ifdef PIOS_PAN
    if (consumed)
#endif
        proc_run_tty(tty);
    *len = consumed;
    unsigned n = pty_master_read(p, data, capacity);
    *closed = !(consumed ? find_shell(tty) : sh) && !p->used;
    if (n) {
        wake_writers(tty);
        if (!p->used)
            for (struct proc *q = procs; q; q = q->next)
                if (q->tty == tty && q->state == PROC_BLOCKED && q->tf->r[7] == SYS_IOCTL)
                    q->state = PROC_READY;
    }
    return n;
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
