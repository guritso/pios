#pragma once
#include <stdint.h>

enum {
    MAX_PROCS = 8,
    MAX_USER_PAGES = 64,
    MAX_FDS = 16,
    MAX_OPEN_FILES = 16,
    MAX_PIPES = 8,
    PIPE_CAPACITY = 4096,
    NSIG = 32,
    PROC_PATH = 160,
    PROC_NAME = 16,
};

enum {
    SIGINT = 2,
    SIGILL = 4,
    SIGKILL = 9,
    SIGSEGV = 11,
    SIGTERM = 15,
    SIGCHLD = 17,
};

enum {
    TRAP_SWI = 0,
    TRAP_IRQ = 1,
    TRAP_DABT = 2,
    TRAP_PABT = 3,
    TRAP_UND = 4,
};

enum {
    SYS_EXIT = 1,
    SYS_YIELD = 2,
    SYS_GETPID = 3,
    SYS_WRITE = 4,
    SYS_KILL = 5,
    SYS_SIGACTION = 6,
    SYS_SIGRETURN = 7,
    SYS_READ = 8,
    SYS_OPEN = 9,
    SYS_CLOSE = 10,
    SYS_PIPE = 11,
    SYS_SPAWN = 12,
    SYS_WAIT = 13,
    SYS_EXEC = 14,
    SYS_TTY = 16,
    SYS_CHDIR = 17,
    SYS_GETCWD = 18,
    SYS_LSEEK = 19,
    SYS_GETDENTS = 20,
    SYS_MKDIR = 21,
    SYS_UNLINK = 22,
    SYS_RMDIR = 23,
    SYS_UTIME = 24,
    SYS_MOVE = 25,
    SYS_MOUNT = 26,
    SYS_UMOUNT = 27,
    SYS_LIGHT = 28,
    SYS_TASK = 29,
    SYS_NET = 30,
    SYS_SHUTDOWN = 31,
    SYS_KLOG = 32,
    SYS_PROCS = 33,
    SYS_JOB = 34,
    SYS_FSLOG = 35,
    SYS_DISKS = 36,
    SYS_CPU = 37,
};

enum {
    SEEK_SET_ = 0,
    SEEK_CUR_ = 1,
    SEEK_END_ = 2,
};

enum {
    INFO_VERSION = 1,
    INFO_UPTIME,
    INFO_MEMINFO,
    INFO_TASKS,
    INFO_NET,
    INFO_KMSG,
};

enum {
    TASK_OP_STOP = 0,
    TASK_OP_START = 1,
};

enum {
    NET_OP_INFO = 0,
    NET_OP_PING,
    NET_OP_PING_STATUS,
    NET_OP_GET,
    NET_OP_GSM,
};

enum {
    FSLOG_LS = 1,
    FSLOG_CAT,
    FSLOG_WRITE,
    FSLOG_TOUCH,
    FSLOG_MKDIR,
    FSLOG_RM,
    FSLOG_RMDIR,
    FSLOG_CD,
    FSLOG_CP,
    FSLOG_MV,
    FSLOG_MOUNT,
    FSLOG_UMOUNT,
    FSLOG_UNKNOWN = 99,
};

enum {
    FD_NONE = 0,
    FD_CONSOLE = 1,
    FD_FAT = 2,
    FD_PIPE = 3,
    FD_DIR = 4,
    FD_VIRTUAL = 5,
};

enum {
    O_RDONLY = 0,
    O_WRONLY = 1,
    O_RDWR = 2,
    O_ACCMODE = 3,
    O_CREAT = 4,
    O_TRUNC = 8,
    O_APPEND = 16,
    O_EXCL = 32,
    O_DIRECTORY = 64,
};

/* Negative errno-style returns used by syscalls and the VFS bridge. */
enum {
    EPERM_ = 1,
    ENOENT_ = 2,
    EINTR_ = 4,
    EIO_ = 5,
    EBADF_ = 9,
    ECHILD_ = 10,
    EAGAIN_ = 11,
    ENOMEM_ = 12,
    EACCES_ = 13,
    EFAULT_ = 14,
    EBUSY_ = 16,
    EEXIST_ = 17,
    EXDEV_ = 18,
    ENODEV_ = 19,
    ENOTDIR_ = 20,
    EISDIR_ = 21,
    EINVAL_ = 22,
    EMFILE_ = 24,
    ENOSPC_ = 28,
    EROFS_ = 30,
    EPIPE_ = 32,
    ENAMETOOLONG_ = 36,
    ENOSYS_ = 38,
    ENOTEMPTY_ = 39,
    ENODATA_ = 61,
    ENETDOWN_ = 100,
    ETIMEDOUT_ = 110,
    ENOTFAT_ = 111,
};

enum proc_state {
    PROC_UNUSED = 0,
    PROC_READY,
    PROC_RUNNING,
    PROC_BLOCKED,
    PROC_ZOMBIE,
};

struct pfd {
    uint8_t type;
    uint8_t flags;
    uint16_t index;
};

struct trapframe {
    uint32_t r[13];
    uint32_t sp_usr;
    uint32_t lr_usr;
    uint32_t pc;
    uint32_t cpsr;
    uint32_t kind;
    uint32_t fsr;
    uint32_t far;
};

struct sigframe {
    struct trapframe tf;
};

struct proc {
    int pid;
    int ppid;
    enum proc_state state;
    int exit_status;
    uintptr_t kstack;
    uintptr_t l2_table;
    struct trapframe *tf;
    uintptr_t user_pages[MAX_USER_PAGES];
    uint32_t user_vas[MAX_USER_PAGES];
    uint8_t user_prot[MAX_USER_PAGES];
    unsigned n_pages;
    uint32_t sig_pending;
    uintptr_t sig_handler[NSIG];
    uintptr_t sig_restorer[NSIG];
    uint32_t cpu_ticks, cpu_ms;
    int tty;
    uint8_t blocked;
    uint8_t is_shell;
    char name[PROC_NAME];
    char cwd[PROC_PATH];
    struct pfd fds[MAX_FDS];
};

void page_init(uintptr_t start, uintptr_t end);
uintptr_t page_alloc(void);
void page_free(uintptr_t pa);
unsigned page_free_count(void);
unsigned page_total_count(void);

/* ARM926 architecture hooks (arch/arm/trap.s, arch/arm/mmu.c). */
void arch_trap_init(void);
void arch_timer_init(unsigned ticks);
int arch_timer_ack(void);
void mmu_init(void);
uintptr_t mmu_l2_alloc(void);
void mmu_l2_free(uintptr_t l2);
int mmu_map_user(uintptr_t l2, uint32_t va, uintptr_t pa, int writeable);
void mmu_switch_user(uintptr_t l2);
struct trapframe *trap_dispatch(struct trapframe *tf);
void trap_enter_user(struct trapframe *tf) __attribute__((noreturn));

/* Process and signal API (kernel/proc.c). */
void proc_init(void);
int proc_create_user(const void *code, unsigned code_size, unsigned stack_pages,
                     uint32_t entry_offset);
int proc_create_elf_mem(const void *elf, unsigned elf_size, unsigned stack_pages,
                        int tty, const char *name);
int proc_spawn_path(const char *path, unsigned stack_pages, int tty, int ppid);
void proc_run(void);
int proc_kill(int pid, int sig);
int proc_wait(int pid, int *status);
struct proc *proc_by_pid(int pid);
void proc_wake_blocked(void);
void proc_list_text(char *out, unsigned cap);
int proc_info_text(int kind, char *out, unsigned cap);
void proc_shell_cwd(int tty, char *out, unsigned cap);
void shell_service(int tty, const char *input, char *reply);
int tty_console_read(int tty, void *buf, uint32_t len);
int tty_console_write(int tty, const void *buf, uint32_t len);
void tty_console_input(int tty, const char *line);
extern volatile unsigned proc_ticks;
extern char proc_stdout[256];
extern unsigned proc_stdout_len;
