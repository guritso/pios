#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/fd.h"
#include "pios/layout.h"
#include "pios/proc.h"
#include "pios/storage.h"

void arch_sched_enter(struct trapframe *tf);
void arch_sched_leave(void) __attribute__((noreturn));

extern const unsigned char sh_elf[];
extern const unsigned sh_elf_len;

int vfs_lookup(const char *base, const char *in, char *rooted, char *native);

static struct proc procs[MAX_PROCS];
static struct proc *current;
static int next_pid = 1;

/* Single CPU, no idle thread. Time charged to a dispatched process includes
 * synchronous system calls. The rest includes polling and kernel work. */
extern uint32_t sys_timer_ms(void);
static unsigned dispatch_ms, process_ms;
static struct {
    unsigned when, total, ms[MAX_PROCS];
    int pid[MAX_PROCS], valid;
} samples[2];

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
}

/* Per-terminal windows prevent one top from resetting the other. */
static void cpu_report(int tty, char *out)
{
    unsigned now = cpu_now();
    charge_cpu(now);
    unsigned dt = now - samples[tty].when;
    unsigned busy = process_ms - samples[tty].total;
    int valid = samples[tty].valid && dt >= 100 && dt <= 3600000 && busy <= dt;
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
    int full = 0;
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        struct proc *p = &procs[i];
        if (p->state == PROC_UNUSED) {
            samples[tty].pid[i] = 0;
            continue;
        }
        char row[56], percent[12] = "-", ms[12] = "-";
        unsigned delta = p->cpu_ms - samples[tty].ms[i];
        if (platform == VITA_BOARD) {
            sprintf(ms, "%u", p->cpu_ms);
            if (valid && samples[tty].pid[i] == p->pid && delta <= dt) {
                unsigned v = (delta * 1000u + dt / 2) / dt;
                sprintf(percent, "%u.%u", v / 10, v % 10);
            }
        }
        samples[tty].pid[i] = p->pid;
        samples[tty].ms[i] = p->cpu_ms;
        sprintf(row, "\n%d %s %s %u", p->pid, percent, ms, p->n_pages * (PAGE_SIZE / 1024));
        if (!full && strlen(out) + strlen(row) + 5 < MSG)
            strcat(out, row);
        else
            full = 1;
    }
    if (full)
        strcat(out, "\n...");
    samples[tty].when = now;
    samples[tty].total = process_ms;
    samples[tty].valid = 1;
}

volatile unsigned proc_ticks;
char proc_stdout[256];
unsigned proc_stdout_len;

enum { TTY_IN_CAP = 512, TTY_OUT_CAP = MSG };

struct ttybuf {
    char in[TTY_IN_CAP];
    unsigned in_head, in_tail, in_count;
    char out[TTY_OUT_CAP];
    unsigned out_len;
};

static struct ttybuf ttys[2];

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
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        if (procs[i].state != PROC_UNUSED)
            fd_close_all(&procs[i]);
        if (procs[i].kstack)
            page_free(procs[i].kstack);
    }
    memset(procs, 0, sizeof procs);
    memset(ttys, 0, sizeof ttys);
    current = NULL;
    next_pid = 1;
    process_ms = 0;
    memset(samples, 0, sizeof samples);
    proc_ticks = 0;
    proc_stdout_len = 0;
    proc_stdout[0] = 0;
    arch_trap_init();
    mmu_init();
    arch_timer_init(328u);
}

struct proc *proc_by_pid(int pid)
{
    if (pid <= 0)
        return NULL;
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        if (procs[i].state != PROC_UNUSED && procs[i].pid == pid)
            return &procs[i];
    }
    return NULL;
}

static int user_range_ok(const struct proc *p, uint32_t va, uint32_t len, int write)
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
                if (write && !p->user_prot[i])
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
    for (unsigned i = 0; i < p->n_pages; ++i)
        page_free(p->user_pages[i]);
    p->n_pages = 0;
    mmu_l2_free(p->l2_table);
    p->l2_table = 0;
}

static void proc_terminate(struct proc *p, int status)
{
    if (!p || p->state == PROC_ZOMBIE || p->state == PROC_UNUSED)
        return;
    if (current == p)
        mmu_switch_user(0);
    fd_close_all(p);
    free_user_pages(p);
    p->exit_status = status;
    p->state = PROC_ZOMBIE;
    p->blocked = 0;
    if (p->ppid > 0) {
        struct proc *parent = proc_by_pid(p->ppid);
        if (parent && parent->state != PROC_UNUSED && parent->state != PROC_ZOMBIE) {
            parent->sig_pending |= 1u << SIGCHLD;
            if (parent->state == PROC_BLOCKED)
                parent->state = PROC_READY;
        }
    }
    proc_wake_blocked();
}

void proc_wake_blocked(void)
{
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        if (procs[i].state == PROC_BLOCKED)
            procs[i].state = PROC_READY;
    }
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

static int elf_read(struct elf_reader *src, unsigned off, void *dst, unsigned len)
{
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
    uintptr_t pa = page_alloc();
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
    img->l2 = mmu_l2_alloc();
    if (!img->l2)
        return -ENOMEM_;
    unsigned max_code = MAX_USER_PAGES - stack_pages;
    for (unsigned i = 0; i < eh.phnum; ++i) {
        struct elf_phdr *ph = &load_phdrs[i];
        if (ph->type != PT_LOAD_ || !ph->memsz)
            continue;
        if (ph->filesz > ph->memsz || ph->memsz > USER_SPAN || ph->vaddr < USER_BASE ||
            ph->vaddr > USER_BASE + USER_SPAN - ph->memsz)
            goto invalid;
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
    if (eh.entry < USER_BASE || eh.entry >= USER_BASE + USER_SPAN ||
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

static void name_copy(char *dst, const char *src)
{
    unsigned i = 0;
    if (src)
        for (; i + 1 < PROC_NAME && src[i]; ++i)
            dst[i] = src[i];
    dst[i] = 0;
}

static int spawn_image(struct elf_image *img, unsigned stack_pages, int tty, int ppid,
                       const char *name, int is_shell, struct proc *parent)
{
    (void)stack_pages;
    struct proc *p = NULL;
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        if (procs[i].state == PROC_UNUSED) {
            p = &procs[i];
            break;
        }
    }
    if (!p) {
        image_free(img);
        return -ENOMEM_;
    }
    uintptr_t kstack = page_alloc();
    if (!kstack) {
        image_free(img);
        return -ENOMEM_;
    }
    memset(p, 0, sizeof *p);
    p->kstack = kstack;
    p->l2_table = img->l2;
    p->n_pages = img->n_pages;
    memcpy(p->user_pages, img->pages, p->n_pages * sizeof p->user_pages[0]);
    memcpy(p->user_vas, img->vas, p->n_pages * sizeof p->user_vas[0]);
    memcpy(p->user_prot, img->prot, p->n_pages * sizeof p->user_prot[0]);
    img->l2 = 0;
    img->n_pages = 0;
    p->pid = next_pid++;
    p->ppid = ppid;
    p->is_shell = (uint8_t)(is_shell != 0);
    name_copy(p->name, name ? name : "elf");
    fd_stdio(p, tty);
    if (parent) {
        p->tty = parent->tty;
        memcpy(p->cwd, parent->cwd, sizeof p->cwd);
        if (fd_inherit(p, parent) < 0)
            fd_stdio(p, parent->tty);
    } else {
        strcpy(p->cwd, "/tmp");
    }
    p->tf = (struct trapframe *)(p->kstack + PAGE_SIZE - sizeof *p->tf);
    memset(p->tf, 0, sizeof *p->tf);
    p->tf->sp_usr = USER_BASE + USER_SPAN;
    p->tf->pc = img->entry & ~1u;
    p->tf->cpsr = (img->entry & 1u) ? 0x30u : 0x10u;
    p->state = PROC_READY;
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
    return spawn_image(&load_tmp, stack_pages, tty, current ? current->pid : 0,
                       name, tty >= 0 ? 1 : 0, NULL);
}

static const char *base_name(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/')
            base = p + 1;
    return *base ? base : "elf";
}

static int spawn_elf_path(const char *cwd, const char *path, unsigned stack_pages, int tty,
                          int ppid, struct proc *parent)
{
    if (!path || !*path)
        return -EINVAL_;
    char rooted[PATH_CAP], native[PATH_CAP];
    int rc = vfs_lookup(cwd, path, rooted, native);
    if (rc)
        return rc;
    fs_init();
    memset(&elf_file, 0, sizeof elf_file);
    FRESULT fr = f_open(&elf_file, native, FA_READ);
    if (fr)
        return fr == FR_NO_FILE || fr == FR_NO_PATH ? -ENOENT_
             : fr == FR_DENIED ? -EACCES_
             : fr == FR_INVALID_NAME ? -EINVAL_
             : -EIO_;
    unsigned size = (unsigned)f_size(&elf_file);
    if (!size) {
        f_close(&elf_file);
        return -EINVAL_;
    }
    struct elf_reader src = {.file = &elf_file, .file_len = size};
    rc = elf_load(&src, stack_pages, &load_tmp);
    f_close(&elf_file);
    if (rc)
        return rc;
    return spawn_image(&load_tmp, stack_pages, tty, ppid, base_name(path),
                       tty >= 0 ? 1 : 0, parent);
}

__attribute__((noinline, used)) int proc_spawn_path(const char *path, unsigned stack_pages,
                                                    int tty, int ppid)
{
    return spawn_elf_path("/tmp", path, stack_pages, tty, ppid, NULL);
}

static int exec_elf_path(struct proc *p, const char *path)
{
    if (!path || !*path)
        return -EINVAL_;
    char rooted[PATH_CAP], native[PATH_CAP];
    int rc = vfs_lookup(p->cwd, path, rooted, native);
    if (rc)
        return rc;
    fs_init();
    memset(&elf_file, 0, sizeof elf_file);
    FRESULT fr = f_open(&elf_file, native, FA_READ);
    if (fr)
        return fr == FR_NO_FILE || fr == FR_NO_PATH ? -ENOENT_
             : fr == FR_DENIED ? -EACCES_
             : fr == FR_INVALID_NAME ? -EINVAL_
             : -EIO_;
    unsigned size = (unsigned)f_size(&elf_file);
    if (!size) {
        f_close(&elf_file);
        return -EINVAL_;
    }
    struct elf_reader src = {.file = &elf_file, .file_len = size};
    rc = elf_load(&src, 2, &load_tmp);
    f_close(&elf_file);
    if (rc)
        return rc;
    mmu_switch_user(0);
    free_user_pages(p);
    p->l2_table = load_tmp.l2;
    p->n_pages = load_tmp.n_pages;
    memcpy(p->user_pages, load_tmp.pages, p->n_pages * sizeof p->user_pages[0]);
    memcpy(p->user_vas, load_tmp.vas, p->n_pages * sizeof p->user_vas[0]);
    memcpy(p->user_prot, load_tmp.prot, p->n_pages * sizeof p->user_prot[0]);
    load_tmp.l2 = 0;
    load_tmp.n_pages = 0;
    name_copy(p->name, base_name(path));
    memset(p->tf, 0, sizeof *p->tf);
    p->tf->sp_usr = USER_BASE + USER_SPAN;
    p->tf->pc = load_tmp.entry & ~1u;
    p->tf->cpsr = (load_tmp.entry & 1u) ? 0x30u : 0x10u;
    p->sig_pending = 0;
    p->blocked = 0;
    memset(p->sig_handler, 0, sizeof p->sig_handler);
    memset(p->sig_restorer, 0, sizeof p->sig_restorer);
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
    struct proc *p = NULL;
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        if (procs[i].state == PROC_UNUSED) {
            p = &procs[i];
            break;
        }
    }
    if (!p)
        return -1;
    memset(p, 0, sizeof *p);
    p->kstack = page_alloc();
    p->l2_table = mmu_l2_alloc();
    if (!p->kstack || !p->l2_table) {
        if (p->kstack)
            page_free(p->kstack);
        mmu_l2_free(p->l2_table);
        p->state = PROC_UNUSED;
        return -1;
    }
    const uint8_t *src = (const uint8_t *)code;
    for (unsigned i = 0; i < code_pages; ++i) {
        uintptr_t pa = page_alloc();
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
        uintptr_t pa = page_alloc();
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
    return p->pid;

fail:
    free_user_pages(p);
    page_free(p->kstack);
    memset(p, 0, sizeof *p);
    return -1;
}

__attribute__((noinline, used)) int proc_kill(int pid, int sig)
{
    if (sig <= 0 || sig >= NSIG)
        return -22;
    struct proc *p = proc_by_pid(pid);
    if (!p || p->state == PROC_ZOMBIE)
        return -3;
    p->sig_pending |= 1u << sig;
    if (p->state == PROC_BLOCKED)
        p->state = PROC_READY;
    return 0;
}

__attribute__((noinline, used)) int proc_wait(int pid, int *status)
{
    struct proc *p = proc_by_pid(pid);
    if (!p || p->state != PROC_ZOMBIE)
        return -1;
    if (status)
        *status = p->exit_status;
    page_free(p->kstack);
    memset(p, 0, sizeof *p);
    return pid;
}

static struct proc *pick_next(void)
{
    unsigned start = current ? (unsigned)(current - procs + 1) : 0;
    for (unsigned off = 0; off < MAX_PROCS; ++off) {
        struct proc *cand = &procs[(start + off) % MAX_PROCS];
        if (cand->state == PROC_READY)
            return cand;
    }
    return NULL;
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
    const char *suffix = current->tty == 0 ? "tty1" : "pts0";
    if (op == FSLOG_UNKNOWN) {
        klog(current->tty == 0 ? "sh.tty1" : "sh.pts0", "unknown command", "ENOENT");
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
    char source[8];
    snprintf(source, sizeof source, "fs.%s", suffix);
    klog(source, cmd, status);
}

static int net_service(struct proc *p, unsigned op, uint32_t in_va, uint32_t out_va,
                       uint32_t cap)
{
    char arg[PROC_PATH], out[MSG];
    int rc;
    if (op == NET_OP_INFO) {
        snprintf(out, sizeof out, "%s %s\nauth rx %u tx %u\nrequest %s",
                 platform == VITA_BOARD    ? "L2CAP"
                 : platform == UNICORN_ARM ? "Unicorn bridge"
                                           : "host wire",
                 online ? "connected" : "offline", auth_rx, auth_tx,
                 tasks[TASK_NET].paused ? "paused"
                 : *fetch               ? "pending"
                                        : "idle");
        return copy_reply(p, out, out_va, cap);
    }
    if (op == NET_OP_PING_STATUS) {
        return copy_reply(p, ping_result[p->tty], out_va, cap);
    }
    rc = copy_string_from_user(p, in_va, arg, sizeof arg);
    if (rc)
        return rc;
    if (op == NET_OP_PING) {
        if (!online || tasks[TASK_NET].paused)
            return -ENETDOWN_;
        if (*fetch)
            return -EBUSY_;
        if (!*arg)
            strcpy(arg, "gateway");
        if (*arg == '-' || strlen(arg) >= sizeof fetch - 5)
            return -EINVAL_;
        for (const char *q = arg; *q; ++q)
            if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                  (*q >= '0' && *q <= '9') || *q == '.' || *q == '-'))
                return -EINVAL_;
        strcpy(fetch, "ping:");
        strcpy(fetch + 5, arg);
        fetch_owner = (enum terminal)p->tty;
        requested = uptime_ms;
        strcpy(ping_result[p->tty], "pending");
        return copy_reply(p, "queued: ping status", out_va, cap);
    }
    if (op != NET_OP_GET && op != NET_OP_GSM)
        return -EINVAL_;
    if (op == NET_OP_GSM && !*arg)
        strcpy(arg, "status");
    if (!online || tasks[TASK_NET].paused)
        return -ENETDOWN_;
    if (*fetch)
        return -EBUSY_;
    if (!*arg || strlen(arg) >= sizeof fetch - 4)
        return -EINVAL_;
    for (const char *q = arg; *q; ++q)
        if ((*q < 'a' || *q > 'z') && (*q < '0' || *q > '9'))
            return -EINVAL_;
    if (op == NET_OP_GSM) {
        strcpy(fetch, "gsm-");
        if (!strcmp(arg, "status"))
            strcpy(fetch, "gsmstatus");
        else
            strcpy(fetch + 4, arg);
    } else {
        strcpy(fetch, arg);
    }
    fetch_owner = (enum terminal)p->tty;
    requested = uptime_ms;
    return copy_reply(p, "queued -> /tmp/http", out_va, cap);
}

static int task_service(unsigned op, const char *name)
{
    if (op != TASK_OP_STOP && op != TASK_OP_START)
        return -EINVAL_;
    for (int i = TASK_LCD; i <= TASK_NET; ++i) {
        if (!strcmp(tasks[i].name, name)) {
            tasks[i].paused = op == TASK_OP_STOP;
            klog("sched", op == TASK_OP_STOP ? "stop" : "start", tasks[i].name);
            return 0;
        }
    }
    return -EINVAL_;
}

static void block_current(void)
{
    if (current) {
        current->blocked = 1;
        current->state = PROC_BLOCKED;
    }
}

static int wait_user(struct proc *p, int pid, uint32_t status_va)
{
    struct proc *child = NULL;
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        struct proc *c = &procs[i];
        if (c->state == PROC_UNUSED || c->ppid != p->pid)
            continue;
        if (pid > 0 && c->pid != pid)
            continue;
        child = c;
        break;
    }
    if (!child)
        return -ECHILD_;
    if (child->state != PROC_ZOMBIE)
        return -EAGAIN_;
    if (status_va) {
        int status = child->exit_status;
        if (copy_to_user(p, status_va, &status, 4))
            return -EFAULT_;
    }
    int cpid = child->pid;
    page_free(child->kstack);
    memset(child, 0, sizeof *child);
    return cpid;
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
        long rc = fd_write(current, fd, (const void *)(uintptr_t)buf, len);
        if (rc == -EAGAIN_) {
            block_current();
            return;
        }
        if (is_pipe && rc >= 0)
            proc_wake_blocked();
        tf->r[0] = (uint32_t)(int)rc;
        break;
    }
    case SYS_READ: {
        int fd = (int)tf->r[0];
        uint32_t buf = tf->r[1], len = tf->r[2];
        if (len && !user_range_ok(current, buf, len, 1)) {
            tf->r[0] = (uint32_t)-EFAULT_;
            break;
        }
        int is_pipe = fd >= 0 && fd < MAX_FDS && current->fds[fd].type == FD_PIPE;
        long rc = fd_read(current, fd, (void *)(uintptr_t)buf, len);
        if (rc == -EAGAIN_) {
            block_current();
            return;
        }
        if (is_pipe && rc >= 0)
            proc_wake_blocked();
        tf->r[0] = (uint32_t)(int)rc;
        break;
    }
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
    case SYS_PIPE: {
        uint32_t out_va = tf->r[0];
        int fds[2];
        int rc = fd_pipe(current, fds);
        if (!rc && copy_to_user(current, out_va, fds, sizeof fds)) {
            fd_close(current, fds[0]);
            fd_close(current, fds[1]);
            rc = -EFAULT_;
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_SPAWN: {
        char path[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
        if (!rc)
            rc = spawn_elf_path(current->cwd, path, 2, current->tty, current->pid, current);
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_WAIT: {
        int rc = wait_user(current, (int)tf->r[0], tf->r[1]);
        if (rc == -EAGAIN_) {
            block_current();
            return;
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_EXEC: {
        char path[PROC_PATH];
        int rc = copy_string_from_user(current, tf->r[0], path, sizeof path);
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
        if (sig <= 0 || sig >= NSIG || sig == SIGKILL) {
            tf->r[0] = (uint32_t)-EINVAL_;
            break;
        }
        if (handler && (!user_range_ok(current, handler & ~1u, 2, 0) ||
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
    case SYS_GETDENTS: {
        int fd = (int)tf->r[0];
        uint32_t va = tf->r[1], cap = tf->r[2];
        char name[PROC_PATH];
        int rc = fd_getdents(current, fd, name, sizeof name);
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
    case SYS_NET:
        tf->r[0] = (uint32_t)net_service(current, tf->r[0], tf->r[1], tf->r[2], tf->r[3]);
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
            log_read(arg, out);
            rc = copy_reply(current, out, tf->r[1], tf->r[2]);
        }
        tf->r[0] = (uint32_t)rc;
        break;
    }
    case SYS_CPU: {
        char out[MSG];
        if ((unsigned)current->tty > 1)
            tf->r[0] = (uint32_t)-EINVAL_;
        else {
            cpu_report(current->tty, out);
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
    case SYS_PROCS: {
        char out[MSG];
        proc_list_text(out, sizeof out);
        tf->r[0] = (uint32_t)copy_reply(current, out, tf->r[0], tf->r[1]);
        break;
    }
    case SYS_JOB: {
        char out[MSG];
        copy_status(out);
        tf->r[0] = (uint32_t)copy_reply(current, out, tf->r[0], tf->r[1]);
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
            p->tf->r[0] = (uint32_t)-EINTR_;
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

struct trapframe *trap_dispatch(struct trapframe *tf)
{
    if (!current)
        arch_sched_leave();
    current->tf = tf;
    switch (tf->kind) {
    case TRAP_SWI:
        handle_syscall(tf);
        break;
    case TRAP_IRQ:
        if (arch_timer_ack()) {
            ++proc_ticks;
            ++current->cpu_ticks;
            if (current->state == PROC_RUNNING && (tf->cpsr & 0x1fu) == 0x10u)
                current->state = PROC_READY;
        }
        break;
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

__attribute__((noinline, used)) void proc_run(void)
{
    for (;;) {
        struct proc *next = pick_next();
        if (!next) {
            switch_current(NULL);
            mmu_switch_user(0);
            return;
        }
        switch_current(next);
        current->state = PROC_RUNNING;
        mmu_switch_user(current->l2_table);
        if (resume_proc(current))
            break;
    }
    arch_sched_enter(current->tf);
}

/* ---------------- Console TTY queues and USR shell ---------------- */

void tty_console_input(int tty, const char *line)
{
    if (tty < 0 || tty > 1 || !line)
        return;
    struct ttybuf *buf = &ttys[tty];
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

int tty_console_read(int tty, void *buf, uint32_t len)
{
    if (tty < 0 || tty > 1)
        return tty < 0 ? 0 : -EBADF_;
    struct ttybuf *t = &ttys[tty];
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
    if (tty > 1)
        return -EBADF_;
    struct ttybuf *t = &ttys[tty];
    for (uint32_t i = 0; i < len && t->out_len + 1 < TTY_OUT_CAP; ++i)
        t->out[t->out_len++] = src[i];
    t->out[t->out_len] = 0;
    return (int)len;
}

static struct proc *find_shell(int tty)
{
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        struct proc *p = &procs[i];
        if (p->state != PROC_UNUSED && p->state != PROC_ZOMBIE && p->is_shell &&
            p->tty == tty)
            return p;
    }
    return NULL;
}

static void reap_shell_zombies(void)
{
    for (unsigned i = 0; i < MAX_PROCS; ++i) {
        struct proc *p = &procs[i];
        if (p->is_shell && p->state == PROC_ZOMBIE) {
            page_free(p->kstack);
            memset(p, 0, sizeof *p);
        }
    }
}

static int spawn_shell(int tty)
{
    if (!sh_elf_len)
        return -ENOENT_;
    reap_shell_zombies();
    struct elf_reader src = {.mem = sh_elf, .mem_len = sh_elf_len};
    int rc = elf_load(&src, 2, &load_tmp);
    if (rc)
        return rc;
    return spawn_image(&load_tmp, 2, tty, 0, "sh", 1, NULL);
}

__attribute__((noinline, used)) void shell_service(int tty, const char *input, char *reply)
{
    if (tty < 0 || tty > 1) {
        strcpy(reply, "EINVAL");
        return;
    }
    struct proc *sh = find_shell(tty);
    if (!sh) {
        int pid = spawn_shell(tty);
        if (pid < 0) {
            klog("proc", "shell", "failed");
            strcpy(reply, "ENOMEM");
            return;
        }
    }
    struct ttybuf *t = &ttys[tty];
    t->out_len = 0;
    t->out[0] = 0;
    tty_console_input(tty, input);
    proc_run();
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
        snprintf(tmp, sizeof tmp, "%s %s\nauth rx %u tx %u\nrequest %s",
                 platform == VITA_BOARD    ? "L2CAP"
                 : platform == UNICORN_ARM ? "Unicorn bridge"
                                           : "host wire",
                 online ? "connected" : "offline", auth_rx, auth_tx,
                 tasks[TASK_NET].paused ? "paused"
                 : *fetch               ? "pending"
                                        : "idle");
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

__attribute__((noinline, used)) void proc_list_text(char *out, unsigned cap)
{
    if (!out || !cap)
        return;
    int n = snprintf(out, cap, "PID PPID STATE TTY TICKS NAME");
    for (unsigned i = 0; i < MAX_PROCS && n > 0 && (unsigned)n < cap; ++i) {
        struct proc *p = &procs[i];
        if (p->state == PROC_UNUSED)
            continue;
        const char *tty = p->tty == 0 ? "tty1" : p->tty == 1 ? "remote" : "-";
        n += snprintf(out + n, cap - (unsigned)n, "\n%d %d %s %s %u %s", p->pid, p->ppid,
                      proc_state_name(p->state), tty, p->cpu_ticks, p->name);
        if (n < 0 || (unsigned)n >= cap) {
            out[cap - 1] = 0;
            return;
        }
    }
}
