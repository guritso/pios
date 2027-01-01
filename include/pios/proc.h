#pragma once
#include <stdint.h>

enum {
    MAX_FDS = 16,
    MAX_OPEN_FILES = 16,
    MAX_PIPES = 8,
    PIPE_CAPACITY = 4096,
    NSIG = 32,
    PROC_PATH = 160,
    PROC_NAME = 16,
    PROC_ARGC = 12,
    PROC_ARG_BYTES = 512,
    /* Room for nine account defaults without consuming the old export budget.
     * Shell export flags use one 32-bit word; exec wire layout is unchanged. */
    PROC_ENVC = 24, PROC_ENV_BYTES = 640,
    NET_TICKET = 8,
};

enum {
    SIGHUP = 1, SIGINT = 2, SIGQUIT = 3, SIGWINCH = 28,
    SIGILL = 4,
    SIGKILL = 9, SIGPIPE = 13,
    SIGSEGV = 11,
    SIGTERM = 15,
    SIGCHLD = 17, SIGCONT = 18, SIGSTOP = 19, SIGTSTP = 20, SIGTTIN = 21,
};

/* SYS_DISKS modes 0 and 1 can sleep until the shared FAT count is ready. */
enum { DISKS_WAIT = 0x100 };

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
    SYS_BT = 38,
    SYS_SWAP = 39,
    SYS_RAM = 40,
    SYS_TMP_SD = 41,
    SYS_FSTAB = 42,
    SYS_PKG = 43,
    /* 44 retired with the display flag. */
    SYS_SPAWNVE = 45, SYS_EXECVE = 46, SYS_GETPGRP = 47, SYS_DUP = 48, SYS_JOBCTL = 49, SYS_ISATTY = 50, SYS_READCMD = 51,
    SYS_IOCTL = 52, SYS_SLEEP_MS = 53, SYS_PIPE2 = 54, SYS_FDTYPE = 55, SYS_PROCSTAT = 56, SYS_SERVICE = 57, SYS_GETDENTS_FULL = 58, SYS_DISPLAY_STATS = 59, SYS_DISPLAY_CAPTURE = 60, SYS_ALLOC_PAGE = 61, SYS_DISPLAY_MODE = 62,
    SYS_CM4_SOCKET = 63, SYS_CLOCK = 64, SYS_SPAWNVE_ATTR = 65, SYS_WAITPID = 66, SYS_FORK = 67, SYS_FCNTL = 68, SYS_STAT = 69, SYS_FSTAT = 70, SYS_ACCESS = 71, SYS_READDIR = 72, SYS_WAITPOSIX = 73, SYS_GETPPID = 74, SYS_SETPGID = 75, SYS_SIGMASK = 76, SYS_SIGACTION_POSIX = 77, SYS_SIGSUSPEND = 78, SYS_KILL_POSIX = 79, SYS_TIMES = 80, SYS_FSYNC = 81, SYS_FTRUNCATE = 82, SYS_RENAME_NOREPLACE = 83,
    SYS_GETUID = 84, SYS_GETGID, SYS_GETEUID, SYS_GETEGID, SYS_SETUID, SYS_SETGID,
    SYS_AUDIO_CONTROL = 90,
    SYS_VIBRATE = 91,
    SYS_SIM = 92,
    SYS_BATTERY = 93,
    SYS_BOOTCTL = 94,
};
enum { WAIT_NOHANG = 1u, WAIT_UNTRACED = 2u, WAIT_CONTINUED = 4u };
enum { SPAWN_NEW_PGROUP = 1u, SPAWN_RESTRICTED = 2u };
struct spawn_attr {
    const char *path;
    unsigned argc;
    char *const *argv;
    char *const *envp;
    unsigned flags;
};

enum { SWAP_OP_STATUS = 0, SWAP_OP_OFF = 2, SWAP_OP_RAM, SWAP_OP_SD, SWAP_OP_SHOW };

enum { SERVICE_LIST, SERVICE_STATUS, SERVICE_START, SERVICE_STOP, SERVICE_RESTART };

enum { BT_OP_STATUS, BT_OP_RECONNECT, BT_OP_PAUSE, BT_OP_RESUME,
       BT_OP_SCAN, BT_OP_LIST, BT_OP_PAIR, BT_OP_CONNECT, BT_OP_FORGET,
       BT_OP_PAIRED, BT_OP_STATS, BT_OP_SCAN_STOP = 13, BT_OP_RADIO, BT_OP_REGS, BT_OP_SAVED_CONNECT, BT_OP_SAVED_FORGET, BT_OP_CM4, BT_OP_HWREGS, BT_OP_AUDIO_STATUS, BT_OP_AUDIO_ON, BT_OP_AUDIO_OFF,
       BT_OP_FALLBACK, BT_OP_FALLBACK_SET /* 11 and 12 retired */ };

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
    INFO_CONSOLE_ACTIONS,
    INFO_BATTERY,
    INFO_AUDIO, INFO_STATUS, INFO_MEMSTAT, INFO_SDIO, INFO_CHARGER,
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
    NET_OP_RESULT,
    NET_OP_CANCEL,
    NET_OP_PKG_LIST,
    NET_OP_PKG_INSTALL,
    NET_OP_PKG_UPDATE,
    NET_OP_WAIT, /* Owner-only blocking wait for a submitted ID. */
    NET_OP_ECHO, /* Authenticated gateway payload echo. */
    NET_OP_PKG_SYNC,
    NET_OP_SPEEDTEST,
    NET_OP_SPEEDTEST_STATUS, /* Owner-only progress snapshot or final result. */
    NET_OP_PKG_WATCH, /* Block until an owner-visible transfer event or completion. */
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
    FD_FB, FD_INPUT, FD_NULL, FD_OVERLAY, FD_PTM,
    FD_WM, FD_WFB, FD_WINPUT, FD_WLOST, FD_UINPUT, FD_AUDIO, FD_AUDIOIN, FD_RADIO, FD_VIDEO,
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
    O_DIRECTORY = 64, FD_CLOEXEC = 128,
    O_PIOS_SERVICE_LOG = 256, /* Only supervisor, canonical managed append path. */
};

/* Negative errno-style returns used by syscalls and the VFS bridge. */
enum {
    EPERM_ = 1,
    ESRCH_ = 3,
    ENOENT_ = 2,
    EINTR_ = 4,
    EIO_ = 5,
    E2BIG_ = 7,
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
    ENOTTY_ = 25,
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
    PROC_ZOMBIE, PROC_STOPPED,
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
    uint32_t mask;
};

int heap_can_alloc(unsigned bytes);

struct exec_backing;
struct user_page {
    uintptr_t pa;
    uint32_t va;
    uint8_t prot;
    uint8_t refault; /* evicted once or reloaded in this reclaim cycle */
    uint16_t file_ref; /* one-based slot in immutable executable backing; 0 for ordinary pages */
};

int restricted_call_allowed(const struct trapframe *tf);

struct credentials { unsigned uid, gid; };
struct proc {
    struct proc *next;
    int pid;
    int ppid;
    enum proc_state state;
    int exit_status;
    uint8_t term_sig, wait_stop, wait_cont, execed;
    uintptr_t kstack;
    uintptr_t l2_table;
    struct trapframe *tf;
    struct user_page *user_pages;
    unsigned n_pages, page_capacity;
    uint32_t anon_next;
    uint32_t sig_pending, sig_mask, suspend_mask;
    uint8_t sig_suspended, restricted;
    uint32_t sig_action_mask[NSIG];
    uint8_t sig_action_flags[NSIG];
    uintptr_t sig_handler[NSIG];
    uintptr_t sig_restorer[NSIG];
    uint32_t cpu_ticks, cpu_ms, top_ms;
    uint32_t cpu_system_ms, children_user_ms, children_system_ms;
    unsigned top_sample;
    int top_pct;
    int tty, waiting_pid;
    char waiting_ticket[NET_TICKET + 1];
    uint8_t blocked;
    uint8_t is_shell;
    int pgid;
    uint32_t tty_written;
    char name[PROC_NAME];
    char cwd[PROC_PATH];
    struct pfd fds[MAX_FDS];
    unsigned job_id, launch_id;
    int background, disowned;
    unsigned wake_ms;
    int sleeping, join_pgid;
    struct exec_backing *exec_file;
    unsigned clean_cursor;
    struct credentials cred;
    uint32_t clean_pin; /* pages just resolved before a scheduler yield */
};

enum { JOB_PREPARE, JOB_QUERY, JOB_TRACK, JOB_FG, JOB_BG, JOB_SIGNAL, JOB_DISOWN, JOB_JOIN };
struct procstat {
    unsigned pid, ppid, state, ticks, ms, kib, when;
    int tty, timed;
    char name[PROC_NAME];
};
/* Local shell renders its directory in userspace, as on an SSH PTY.
 * Only the login shell may set the LCD editor's own prompt. */
struct local_prompt { char directory[PROC_PATH]; unsigned error_marker; };
int console_history_add(int tty, const char *text);
int console_set_prompt(int tty, const struct local_prompt *prompt);
struct job_info {
    unsigned id;
    int pid, state;
    char name[PROC_NAME];
};

void page_init(uintptr_t start, uintptr_t end);
uintptr_t page_alloc(void);
void page_free(uintptr_t pa);
unsigned page_free_count(void);
unsigned page_total_count(void);

/* ARM926 architecture hooks (arch/arm/trap.s, arch/arm/mmu.c). */
void arch_trap_init(void);
void arch_timer_init(void);
int arch_timer_ack(void);
void mmu_init(void);
uintptr_t mmu_l2_alloc(void);
void mmu_l2_free(uintptr_t l2);
int mmu_map_user(uintptr_t l2, uint32_t va, uintptr_t pa, int writeable);
void mmu_switch_user(uintptr_t l2);
void mmu_unmap_user(uintptr_t l2, uint32_t va);
void arch_mmu_flush(void);
struct trapframe *trap_dispatch(struct trapframe *tf);
void trap_enter_user(struct trapframe *tf) __attribute__((noreturn));

/* Process and signal API (kernel/proc.c). */
void proc_init(void);
struct bin_image;
int proc_validate_app(struct bin_image *image);
int proc_create_user(const void *code, unsigned code_size, unsigned stack_pages,
                     uint32_t entry_offset);
int proc_create_elf_mem(const void *elf, unsigned elf_size, unsigned stack_pages,
                        int tty, const char *name);
int proc_spawn_path(const char *path, unsigned stack_pages, int tty, int ppid);
void proc_run(void);
int proc_ssh_step(void (*run)(void *), void *arg);
int proc_kill(int pid, int sig);
void proc_suspend_group(int pid);
void proc_resume_group(int pid);
void proc_interrupt_group(int pid);
int tty_device_access(const struct proc *p);
int tty_local_control(const struct proc *p);
int tty_foreground_child(const struct proc *p,int target);
int tty_camera_visible(const struct proc *p);
int console_camera_target(int *target);
int proc_wait(int pid, int *status);
enum { SWAPPED = 1 };
struct proc *proc_by_pid(int pid);
int proc_pid_at(unsigned index);
struct proc *proc_path_lookup(const char *path, const char *suffix);
unsigned proc_status_snapshot(const struct proc *p, char *buf, unsigned cap);
int proc_exec_volume_busy(unsigned drive);
void proc_wake_blocked(void);
void proc_storage_wake(void);
void proc_input_wake(int pid);
void proc_fb_wake(int pid);
void proc_net_wake(int pid);
int tty_session_open(void);
int ptm_open(struct proc *owner, int fd);
void ptm_close(const struct proc *owner, int fd);
int ptm_read(const struct proc *owner, int fd, void *buf, unsigned len);
int ptm_write(const struct proc *owner, int fd, const void *buf, unsigned len);
int tty_session_exec(const char *command, struct pfd *peer);
int tty_session_result(int tty);
int tty_session_lookup(unsigned id);
void tty_session_close(int tty);
void tty_sessions_reset(void);
int tty_vt_prepare(unsigned slot);
int tty_vt_login(int tty);
void tty_vt_login_output(int tty, char *reply);
int tty_vt_launch_background(int tty, const char *path);
const char *tty_vt_shortcut(int tty,unsigned key);
int tty_keypad_reading(int tty);
void tty_keypad_input(int tty, const char *text, unsigned char end);
int tty_local_reading(void);
void tty_local_input(const char *text, unsigned char end);
int tty_master_io(int tty, const uint8_t *, unsigned *, uint8_t *, unsigned, int *);
void tty_master(int tty, const char *command, char *reply);
void tty_drain(int tty, char *out, int hex);
void tty_foreground(int tty, const char *ticket, int interrupt, char *reply);
void proc_list_text(char *out, unsigned cap);
void proc_top_sample(int reset);
unsigned proc_top_page(unsigned *offset, char *out, unsigned rows, unsigned stride);
int proc_info_text(int kind, char *out, unsigned cap);
void proc_shell_cwd(int tty, char *out, unsigned cap);
void shell_service(int tty, const char *input, char *reply);
int tty_console_read(int tty, void *buf, uint32_t len);
int tty_console_write(int tty, const void *buf, uint32_t len);
void tty_console_input(int tty, const char *line);
extern volatile unsigned proc_ticks;
extern char proc_stdout[256];
extern unsigned proc_stdout_len;

enum { PIOS_SIG_SETMASK=0, PIOS_SIG_BLOCK=1, PIOS_SIG_UNBLOCK=2 };
enum { PIOS_SA_NOCLDSTOP=1, PIOS_SA_NODEFER=2, PIOS_SA_RESETHAND=4 };
struct pios_sigaction { uint32_t handler, restorer, mask, flags; };

struct pios_times { uint32_t user_ms, system_ms, children_user_ms, children_system_ms; };

int cred_call(struct proc *, unsigned, unsigned);
int user_call_allowed(unsigned);
int path_allowed(const struct proc *, const char *, int);
unsigned fat_permissions(const char *);
unsigned oom_releasable(const struct proc *, const struct proc *);
extern unsigned oom_kills;
