#include "pios/bootctl.h"
/* Freestanding Thumb user runtime for the PiOS SVC ABI. */
#pragma once
#include <stdint.h>
#include "pios/proc.h"
#include "pios/termios.h"

enum { OUT_CAP = 208, LINE_CAP = 112 };

static inline long svc3(unsigned num, uint32_t a0, uint32_t a1, uint32_t a2)
{
    register uint32_t r0 __asm__("r0") = a0;
    register uint32_t r1 __asm__("r1") = a1;
    register uint32_t r2 __asm__("r2") = a2;
    register uint32_t r7 __asm__("r7") = num;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (long)r0;
}

static inline long svc4(unsigned num, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    register uint32_t r0 __asm__("r0") = a0;
    register uint32_t r1 __asm__("r1") = a1;
    register uint32_t r2 __asm__("r2") = a2;
    register uint32_t r3 __asm__("r3") = a3;
    register uint32_t r7 __asm__("r7") = num;
    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r7)
                     : "memory");
    return (long)r0;
}

static inline int sys_ioctl(int fd, unsigned request, void *arg)
{
    return svc3(SYS_IOCTL, fd, request, (uintptr_t)arg);
}

static inline int tcgetattr(int fd, struct termios *attr) { return sys_ioctl(fd, TCGETS, attr); }
static inline int tcsetattr(int fd, int op, const struct termios *attr)
{
    return sys_ioctl(fd, op, (void *)attr);
}

static inline int sys_read(int fd, void *buf, uint32_t len)
{
    return (int)svc3(SYS_READ, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}

static inline int sys_write(int fd, const void *buf, uint32_t len)
{
    return (int)svc3(SYS_WRITE, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}

static inline int sys_open(const char *path, int flags)
{
    return (int)svc3(SYS_OPEN, (uint32_t)(uintptr_t)path, (uint32_t)flags, 0);
}

static inline int sys_close(int fd) { return (int)svc3(SYS_CLOSE, (uint32_t)fd, 0, 0); }

static inline int sys_chdir(const char *path)
{
    return (int)svc3(SYS_CHDIR, (uint32_t)(uintptr_t)path, 0, 0);
}

static inline int sys_getcwd(char *out, unsigned cap)
{
    return (int)svc3(SYS_GETCWD, (uint32_t)(uintptr_t)out, cap, 0);
}

static inline int sys_lseek(int fd, int offset, int whence)
{
    return (int)svc3(SYS_LSEEK, (uint32_t)fd, (uint32_t)offset, (uint32_t)whence);
}

static inline int sys_getdents(int fd, char *name, unsigned cap)
{
    return (int)svc3(SYS_GETDENTS, (uint32_t)fd, (uint32_t)(uintptr_t)name, cap);
}

static inline int sys_getdents_full(int fd, char *name, unsigned cap)
{
    return (int)svc3(SYS_GETDENTS_FULL, (uint32_t)fd, (uint32_t)(uintptr_t)name, cap);
}

static inline int sys_mkdir(const char *path)
{
    return (int)svc3(SYS_MKDIR, (uint32_t)(uintptr_t)path, 0, 0);
}

static inline int sys_unlink(const char *path)
{
    return (int)svc3(SYS_UNLINK, (uint32_t)(uintptr_t)path, 0, 0);
}

static inline int sys_rmdir(const char *path)
{
    return (int)svc3(SYS_RMDIR, (uint32_t)(uintptr_t)path, 0, 0);
}

static inline int sys_utime(const char *path)
{
    return (int)svc3(SYS_UTIME, (uint32_t)(uintptr_t)path, 0, 0);
}

static inline int sys_move(const char *src, const char *dst, int move)
{
    return (int)svc3(SYS_MOVE, (uint32_t)(uintptr_t)src, (uint32_t)(uintptr_t)dst,
                     (uint32_t)move);
}

static inline int sys_mount(const char *path, char *out, unsigned cap)
{
    return (int)svc3(SYS_MOUNT, (uint32_t)(uintptr_t)path, (uint32_t)(uintptr_t)out, cap);
}

static inline int sys_umount(const char *path)
{
    return (int)svc3(SYS_UMOUNT, (uint32_t)(uintptr_t)path, 0, 0);
}

static inline int sys_light(unsigned val) { return (int)svc3(SYS_LIGHT, val, 0, 0); }

static inline int sys_task(int op, const char *name)
{
    return (int)svc3(SYS_TASK, (uint32_t)op, (uint32_t)(uintptr_t)name, 0);
}

static inline int sys_net(int op, const char *in, char *out, unsigned cap)
{
    return (int)svc4(SYS_NET, (uint32_t)op, (uint32_t)(uintptr_t)in, (uint32_t)(uintptr_t)out,
                     cap);
}

static inline int sys_shutdown(void) { return (int)svc3(SYS_SHUTDOWN, 0, 0, 0); }

static inline int sys_klog(const char *arg, char *out, unsigned cap)
{
    return (int)svc3(SYS_KLOG, (uint32_t)(uintptr_t)arg, (uint32_t)(uintptr_t)out, cap);
}

static inline int sys_procs(char *out, unsigned cap)
{
    return (int)svc3(SYS_PROCS, (uint32_t)(uintptr_t)out, cap, 0);
}

static inline int sys_job(char *out, unsigned cap)
{
    return (int)svc3(SYS_JOB, (uint32_t)(uintptr_t)out, cap, 0);
}

static inline int sys_fslog(unsigned op, int code)
{
    return (int)svc3(SYS_FSLOG, op, (uint32_t)code, 0);
}

static inline int sys_spawn(const char *path, unsigned argc, char *const *argv)
{
    return (int)svc3(SYS_SPAWN, (uint32_t)(uintptr_t)path, argc, (uint32_t)(uintptr_t)argv);
}

static inline int sys_wait(int pid, int *status)
{
    return (int)svc3(SYS_WAIT, (uint32_t)pid, (uint32_t)(uintptr_t)status, 0);
}
/* pid > 0 selects one child, -1 selects any child. WAIT_NOHANG never blocks. */
static inline int sys_waitpid(int pid, int *status, unsigned options)
{
    return (int)svc3(SYS_WAITPID, (uint32_t)pid, (uintptr_t)status, options);
}

static inline int sys_tty(void) { return (int)svc3(SYS_TTY, 0, 0, 0); }

static inline unsigned text_len(const char *s)
{
    unsigned n = 0;
    while (s[n])
        ++n;
    return n;
}

static inline int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static inline void copy_str(char *dst, const char *src)
{
    while (*src)
        *dst++ = *src++;
    *dst = 0;
}

static inline void put(const char *s)
{
    unsigned n = text_len(s);
    if (n)
        sys_write(1, s, n);
}

static inline void put_uint(unsigned v)
{
    char tmp[11];
    unsigned n = 0;
    if (!v)
        tmp[n++] = '0';
    else {
        while (v) {
            tmp[n++] = (char)('0' + v % 10);
            v /= 10;
        }
    }
    while (n)
        sys_write(1, &tmp[--n], 1);
}

static inline void put_status(int rc)
{
    if (rc < 0) {
        put("-");
        put_uint(0u - (unsigned)rc);
        return;
    }
    put_uint((unsigned)rc);
}

static inline void err_text(const char *s)
{
    sys_write(2, s, text_len(s));
}

static inline void put_err(int rc)
{
    if (!rc)
        return;
    switch (-rc) {
    case EPERM_:
        err_text("EPERM");
        return;
    case ENOENT_:
        err_text("ENOENT");
        return;
    case EINTR_:
        err_text("EINTR");
        return;
    case E2BIG_:
        err_text("E2BIG");
        return;
    case EIO_:
        err_text("EIO");
        return;
    case EBADF_:
        err_text("EBADF");
        return;
    case ECHILD_:
        err_text("ECHILD");
        return;
    case EAGAIN_:
        err_text("EAGAIN");
        return;
    case ENOMEM_:
        err_text("ENOMEM");
        return;
    case EACCES_:
        err_text("EACCES");
        return;
    case EFAULT_:
        err_text("EFAULT");
        return;
    case EBUSY_:
        err_text("EBUSY");
        return;
    case EEXIST_:
        err_text("EEXIST");
        return;
    case EXDEV_:
        err_text("EXDEV: use cp");
        return;
    case ENODEV_:
        err_text("ENODEV");
        return;
    case ENOTDIR_:
        err_text("ENOTDIR");
        return;
    case EISDIR_:
        err_text("EISDIR");
        return;
    case EINVAL_:
        err_text("EINVAL");
        return;
    case EMFILE_:
        err_text("EMFILE");
        return;
    case ENOSPC_:
        err_text("ENOSPC");
        return;
    case EROFS_:
        err_text("EROFS");
        return;
    case EPIPE_:
        err_text("EPIPE");
        return;
    case ENAMETOOLONG_:
        err_text("ENAMETOOLONG");
        return;
    case ENOSYS_:
        err_text("ENOSYS");
        return;
    case ENOTEMPTY_:
        err_text("ENOTEMPTY");
        return;
    case ENODATA_:
        err_text("ENODATA: clock");
        return;
    case ENETDOWN_:
        err_text("ENETDOWN");
        return;
    case ETIMEDOUT_:
        err_text("ETIMEDOUT");
        return;
    case ENOTFAT_:
        err_text("ENOTFAT");
        return;
    default:
        err_text("-E");
        unsigned n = 0, v = 0u - (unsigned)rc;
        char digits[10];
        do { digits[n++] = '0' + v % 10; v /= 10; } while (v);
        while (n) sys_write(2, &digits[--n], 1);
        return;
    }
}

static inline void append_char(char *dst, unsigned *used, unsigned cap, char c)
{
    if (*used + 1 < cap) {
        dst[*used] = c;
        ++*used;
        dst[*used] = 0;
    }
}

static inline void append_text(char *dst, unsigned *used, unsigned cap, const char *src)
{
    while (*src)
        append_char(dst, used, cap, *src++);
}

static inline void append_uint(char *dst, unsigned *used, unsigned cap, unsigned v)
{
    char tmp[11];
    unsigned n = 0;
    if (!v)
        tmp[n++] = '0';
    else {
        while (v) {
            tmp[n++] = (char)('0' + v % 10);
            v /= 10;
        }
    }
    while (n)
        append_char(dst, used, cap, tmp[--n]);
}

static inline int parse_u32(const char *s, unsigned *out)
{
    unsigned n = 0;
    while (*s) {
        unsigned c = (unsigned)(*s++ - '0');
        if (c > 9 || n > (0xFFFFFFFFu - c) / 10)
            return 0;
        n = n * 10 + c;
    }
    *out = n;
    return 1;
}


__attribute__((noreturn)) static inline void sys_exit(int status)
{
    svc3(SYS_EXIT, (uint32_t)status, 0, 0);
    for (;;) {}
}

static inline int sys_getuid(void) { return svc3(SYS_GETUID, 0, 0, 0); }
static inline int sys_getgid(void) { return svc3(SYS_GETGID, 0, 0, 0); }
static inline int sys_geteuid(void) { return svc3(SYS_GETEUID, 0, 0, 0); }
static inline int sys_getegid(void) { return svc3(SYS_GETEGID, 0, 0, 0); }
static inline int sys_setuid(unsigned id) { return svc3(SYS_SETUID, id, 0, 0); }
static inline int sys_setgid(unsigned id) { return svc3(SYS_SETGID, id, 0, 0); }
