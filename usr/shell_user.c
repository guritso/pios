/* Freestanding USR-mode shell. Console input uses SYS_READ and every command
 * uses descriptor or small service syscalls; there is no privileged fallback. */
#include <stdint.h>
#include "pios/proc.h"

enum { OUT_CAP = 208, LINE_CAP = 112 };

/* No libgcc in the user ELF; armv5te has no hardware divide. */
unsigned __aeabi_uidiv(unsigned n, unsigned d)
{
    if (!d)
        return 0;
    unsigned q = 0, r = 0;
    for (int i = 31; i >= 0; --i) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) {
            r -= d;
            q |= 1u << i;
        }
    }
    return q;
}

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

static int sys_read(int fd, void *buf, uint32_t len)
{
    return (int)svc3(SYS_READ, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}

static int sys_write(int fd, const void *buf, uint32_t len)
{
    return (int)svc3(SYS_WRITE, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}

static int sys_open(const char *path, int flags)
{
    return (int)svc3(SYS_OPEN, (uint32_t)(uintptr_t)path, (uint32_t)flags, 0);
}

static int sys_close(int fd) { return (int)svc3(SYS_CLOSE, (uint32_t)fd, 0, 0); }

static int sys_chdir(const char *path)
{
    return (int)svc3(SYS_CHDIR, (uint32_t)(uintptr_t)path, 0, 0);
}

static int sys_getcwd(char *out, unsigned cap)
{
    return (int)svc3(SYS_GETCWD, (uint32_t)(uintptr_t)out, cap, 0);
}

static int sys_lseek(int fd, int offset, int whence)
{
    return (int)svc3(SYS_LSEEK, (uint32_t)fd, (uint32_t)offset, (uint32_t)whence);
}

static int sys_getdents(int fd, char *name, unsigned cap)
{
    return (int)svc3(SYS_GETDENTS, (uint32_t)fd, (uint32_t)(uintptr_t)name, cap);
}

static int sys_mkdir(const char *path)
{
    return (int)svc3(SYS_MKDIR, (uint32_t)(uintptr_t)path, 0, 0);
}

static int sys_unlink(const char *path)
{
    return (int)svc3(SYS_UNLINK, (uint32_t)(uintptr_t)path, 0, 0);
}

static int sys_rmdir(const char *path)
{
    return (int)svc3(SYS_RMDIR, (uint32_t)(uintptr_t)path, 0, 0);
}

static int sys_utime(const char *path)
{
    return (int)svc3(SYS_UTIME, (uint32_t)(uintptr_t)path, 0, 0);
}

static int sys_move(const char *src, const char *dst, int move)
{
    return (int)svc3(SYS_MOVE, (uint32_t)(uintptr_t)src, (uint32_t)(uintptr_t)dst,
                     (uint32_t)move);
}

static int sys_mount(const char *path, char *out, unsigned cap)
{
    return (int)svc3(SYS_MOUNT, (uint32_t)(uintptr_t)path, (uint32_t)(uintptr_t)out, cap);
}

static int sys_umount(const char *path)
{
    return (int)svc3(SYS_UMOUNT, (uint32_t)(uintptr_t)path, 0, 0);
}

static int sys_light(unsigned val) { return (int)svc3(SYS_LIGHT, val, 0, 0); }

static int sys_task(int op, const char *name)
{
    return (int)svc3(SYS_TASK, (uint32_t)op, (uint32_t)(uintptr_t)name, 0);
}

static int sys_net(int op, const char *in, char *out, unsigned cap)
{
    return (int)svc4(SYS_NET, (uint32_t)op, (uint32_t)(uintptr_t)in, (uint32_t)(uintptr_t)out,
                     cap);
}

static int sys_shutdown(void) { return (int)svc3(SYS_SHUTDOWN, 0, 0, 0); }

static int sys_klog(const char *arg, char *out, unsigned cap)
{
    return (int)svc3(SYS_KLOG, (uint32_t)(uintptr_t)arg, (uint32_t)(uintptr_t)out, cap);
}

static int sys_procs(char *out, unsigned cap)
{
    return (int)svc3(SYS_PROCS, (uint32_t)(uintptr_t)out, cap, 0);
}

static int sys_job(char *out, unsigned cap)
{
    return (int)svc3(SYS_JOB, (uint32_t)(uintptr_t)out, cap, 0);
}

static int sys_fslog(unsigned op, int code)
{
    return (int)svc3(SYS_FSLOG, op, (uint32_t)code, 0);
}

static int sys_spawn(const char *path)
{
    return (int)svc3(SYS_SPAWN, (uint32_t)(uintptr_t)path, 0, 0);
}

static int sys_wait(int pid, int *status)
{
    return (int)svc3(SYS_WAIT, (uint32_t)pid, (uint32_t)(uintptr_t)status, 0);
}

static int sys_tty(void) { return (int)svc3(SYS_TTY, 0, 0, 0); }

static char line[LINE_CAP];
static char cbuf[OUT_CAP];
static char pbuf[PROC_PATH];
static char abuf[PROC_PATH];
static char top_out[OUT_CAP];
static char top_tmp[OUT_CAP];

static unsigned text_len(const char *s)
{
    unsigned n = 0;
    while (s[n])
        ++n;
    return n;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static void copy_str(char *dst, const char *src)
{
    while (*src)
        *dst++ = *src++;
    *dst = 0;
}

static void put(const char *s)
{
    unsigned n = text_len(s);
    if (n)
        sys_write(1, s, n);
}

static void put_uint(unsigned v)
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

static void put_status(int rc)
{
    if (rc < 0) {
        put("-");
        put_uint((unsigned)(-rc));
        return;
    }
    put_uint((unsigned)rc);
}

static void put_err(int rc)
{
    if (!rc)
        return;
    switch (-rc) {
    case EPERM_:
        put("EPERM");
        return;
    case ENOENT_:
        put("ENOENT");
        return;
    case EINTR_:
        put("EINTR");
        return;
    case EIO_:
        put("EIO");
        return;
    case EBADF_:
        put("EBADF");
        return;
    case ECHILD_:
        put("ECHILD");
        return;
    case EAGAIN_:
        put("EAGAIN");
        return;
    case ENOMEM_:
        put("ENOMEM");
        return;
    case EACCES_:
        put("EACCES");
        return;
    case EFAULT_:
        put("EFAULT");
        return;
    case EBUSY_:
        put("EBUSY");
        return;
    case EEXIST_:
        put("EEXIST");
        return;
    case EXDEV_:
        put("EXDEV: use cp");
        return;
    case ENODEV_:
        put("ENODEV");
        return;
    case ENOTDIR_:
        put("ENOTDIR");
        return;
    case EISDIR_:
        put("EISDIR");
        return;
    case EINVAL_:
        put("EINVAL");
        return;
    case EMFILE_:
        put("EMFILE");
        return;
    case ENOSPC_:
        put("ENOSPC");
        return;
    case EROFS_:
        put("EROFS");
        return;
    case EPIPE_:
        put("EPIPE");
        return;
    case ENAMETOOLONG_:
        put("ENAMETOOLONG");
        return;
    case ENOSYS_:
        put("ENOSYS");
        return;
    case ENOTEMPTY_:
        put("ENOTEMPTY");
        return;
    case ENODATA_:
        put("ENODATA: clock");
        return;
    case ENETDOWN_:
        put("ENETDOWN");
        return;
    case ETIMEDOUT_:
        put("ETIMEDOUT");
        return;
    case ENOTFAT_:
        put("ENOTFAT");
        return;
    default:
        put("-E");
        put_uint((unsigned)(-rc));
        return;
    }
}

static void append_char(char *dst, unsigned *used, unsigned cap, char c)
{
    if (*used + 1 < cap) {
        dst[*used] = c;
        ++*used;
        dst[*used] = 0;
    }
}

static void append_text(char *dst, unsigned *used, unsigned cap, const char *src)
{
    while (*src)
        append_char(dst, used, cap, *src++);
}

static void append_uint(char *dst, unsigned *used, unsigned cap, unsigned v)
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

static char *word(char **cursor)
{
    char *p = *cursor, *start = p;
    if (*p == '"') {
        start = ++p;
        while (*p && *p != '"')
            ++p;
        if (!*p || (p[1] && p[1] != ' '))
            return 0;
        *p++ = 0;
    } else {
        while (*p && *p != ' ')
            ++p;
        if (*p)
            *p++ = 0;
    }
    while (*p == ' ')
        ++p;
    *cursor = p;
    return start;
}

static int parse_u32(const char *s, unsigned *out)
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

static int shell_canon(const char *base, const char *in, char *out)
{
    copy_str(out, *in == '/' ? "/" : base);
    while (*in) {
        if (*in == '/') {
            ++in;
            continue;
        }
        const char *start = in;
        while (*in && *in != '/') {
            unsigned char c = (unsigned char)*in;
            if (c < 32 || c > 126 || c == '\\' || c == ':' || c == '*' || c == '?' ||
                c == '"' || c == '<' || c == '>' || c == '|')
                return 0;
            ++in;
        }
        unsigned n = (unsigned)(in - start);
        if (n == 1 && start[0] == '.')
            continue;
        if (n == 2 && start[0] == '.' && start[1] == '.') {
            unsigned len = text_len(out);
            if (len > 1) {
                char *slash = 0;
                for (unsigned i = 0; i < len; ++i)
                    if (out[i] == '/')
                        slash = out + i;
                if (slash) {
                    if (slash == out)
                        slash[1] = 0;
                    else
                        *slash = 0;
                }
            }
            continue;
        }
        if (start[n - 1] == '.' || start[n - 1] == ' ')
            return 0;
        unsigned len = text_len(out);
        if (out[1]) {
            if (len + 2 > PROC_PATH)
                return 0;
            out[len++] = '/';
            out[len] = 0;
        }
        if (len + n >= PROC_PATH)
            return 0;
        for (unsigned i = 0; i < n; ++i)
            out[len + i] = start[i];
        out[len + n] = 0;
    }
    return 1;
}

static int read_all(const char *path, char *buf, unsigned cap)
{
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0)
        return fd;
    unsigned total = 0;
    while (total + 1 < cap) {
        int n = sys_read(fd, buf + total, cap - 1 - total);
        if (n < 0) {
            sys_close(fd);
            return n;
        }
        if (!n)
            break;
        total += (unsigned)n;
    }
    buf[total] = 0;
    int rc = sys_close(fd);
    return rc < 0 ? rc : (int)total;
}

static void do_run(char *arg)
{
    while (*arg == ' ')
        ++arg;
    if (!*arg) {
        put("EINVAL");
        return;
    }
    char *end = arg;
    while (*end)
        ++end;
    while (end > arg && end[-1] == ' ')
        --end;
    *end = 0;
    int pid = sys_spawn(arg);
    if (pid < 0) {
        put_err(pid);
        return;
    }
    int status = 0;
    int rc = sys_wait(pid, &status);
    if (rc < 0) {
        put_err(rc);
        return;
    }
    put("exit ");
    put_status(status);
}

static void cmd_light(char *arg)
{
    unsigned n = 0;
    for (const char *p = arg; *p; ++p) {
        if (*p < '0' || *p > '9') {
            put("EINVAL");
            return;
        }
        n = n * 10 + (unsigned)(*p - '0');
        if (n > 100) {
            put("EINVAL");
            return;
        }
    }
    if (!n) {
        put("EINVAL");
        return;
    }
    int rc = sys_light(n);
    if (rc < 0)
        put_err(rc);
    else
        put("OK");
}

static void cmd_ls(char *arg)
{
    while (*arg == ' ')
        ++arg;
    char *cursor = arg;
    char *first = word(&cursor);
    if (!first || (sys_getcwd(pbuf, sizeof pbuf) < 0) ||
        !shell_canon(pbuf, first, abuf)) {
        sys_fslog(FSLOG_LS, -EINVAL_);
        put("EINVAL");
        return;
    }
    if (str_eq(abuf, "/")) {
        put("/tmp /sd /internal /stock /proc");
        return;
    }
    if (str_eq(abuf, "/proc")) {
        put("version uptime meminfo tasks net kmsg");
        return;
    }
    unsigned offset = 0;
    if (!parse_u32(cursor, &offset)) {
        sys_fslog(FSLOG_LS, -EINVAL_);
        put("EINVAL");
        return;
    }
    int fd = sys_open(abuf, O_RDONLY | O_DIRECTORY);
    if (fd < 0) {
        sys_fslog(FSLOG_LS, fd);
        put_err(fd);
        return;
    }
    unsigned used = 0, seen = 0;
    cbuf[0] = 0;
    int rc = 0;
    for (;;) {
        int kind = sys_getdents(fd, pbuf, sizeof pbuf);
        if (kind < 0) {
            rc = kind;
            break;
        }
        if (!kind)
            break;
        if (seen < offset) {
            ++seen;
            continue;
        }
        unsigned slen = text_len(pbuf);
        if (used + slen + 24 >= OUT_CAP) {
            append_text(cbuf, &used, OUT_CAP, "[offset ");
            append_uint(cbuf, &used, OUT_CAP, seen);
            append_char(cbuf, &used, OUT_CAP, ']');
            break;
        }
        for (unsigned i = 0; i < slen; ++i)
            append_char(cbuf, &used, OUT_CAP, pbuf[i]);
        if (kind == 2)
            append_char(cbuf, &used, OUT_CAP, '/');
        append_char(cbuf, &used, OUT_CAP, '\n');
        ++seen;
    }
    sys_close(fd);
    if (rc < 0) {
        sys_fslog(FSLOG_LS, rc);
        put_err(rc);
        return;
    }
    if (used && cbuf[used - 1] == '\n') {
        --used;
        cbuf[used] = 0;
    }
    if (!used)
        put("(empty)");
    else
        put(cbuf);
}

static void cmd_cat(char *arg)
{
    while (*arg == ' ')
        ++arg;
    char *cursor = arg;
    char *first = word(&cursor);
    if (!first || !*first) {
        sys_fslog(FSLOG_CAT, -EINVAL_);
        put("EINVAL");
        return;
    }
    unsigned offset = 0;
    if (!parse_u32(cursor, &offset)) {
        sys_fslog(FSLOG_CAT, -EINVAL_);
        put("EINVAL");
        return;
    }
    int fd = sys_open(first, O_RDONLY);
    if (fd < 0) {
        sys_fslog(FSLOG_CAT, fd);
        put_err(fd);
        return;
    }
    long end = sys_lseek(fd, 0, SEEK_END_);
    if (end < 0) {
        sys_close(fd);
        sys_fslog(FSLOG_CAT, (int)end);
        put_err((int)end);
        return;
    }
    unsigned size = (unsigned)end;
    if (offset > size) {
        sys_close(fd);
        sys_fslog(FSLOG_CAT, -EINVAL_);
        put("EINVAL");
        return;
    }
    long pos = sys_lseek(fd, (int)offset, SEEK_SET_);
    if (pos < 0) {
        sys_close(fd);
        sys_fslog(FSLOG_CAT, (int)pos);
        put_err((int)pos);
        return;
    }
    int n = sys_read(fd, cbuf, OUT_CAP - 24);
    int close_rc = sys_close(fd);
    if (n < 0 || close_rc < 0) {
        int err = n < 0 ? n : close_rc;
        sys_fslog(FSLOG_CAT, err);
        put_err(err);
        return;
    }
    for (int i = 0; i < n; ++i) {
        char c = cbuf[i];
        if (c != '\n' && ((unsigned char)c < 32 || (unsigned char)c > 126))
            c = '.';
        cbuf[i] = c;
    }
    unsigned used = (unsigned)n;
    cbuf[used] = 0;
    if (offset + (unsigned)n < size) {
        append_text(cbuf, &used, OUT_CAP, "\n[offset ");
        append_uint(cbuf, &used, OUT_CAP, offset + (unsigned)n);
        append_char(cbuf, &used, OUT_CAP, ']');
    }
    put(cbuf);
}

static void cmd_write(char *arg)
{
    while (*arg == ' ')
        ++arg;
    char *cursor = arg;
    char *first = word(&cursor);
    if (!first || !*first) {
        sys_fslog(FSLOG_WRITE, -EINVAL_);
        put("EINVAL");
        return;
    }
    int fd = sys_open(first, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        sys_fslog(FSLOG_WRITE, fd);
        put_err(fd);
        return;
    }
    int code = 0;
    unsigned len = text_len(cursor);
    if (len) {
        int w = sys_write(fd, cursor, len);
        if (w < 0)
            code = w;
        else if ((unsigned)w != len)
            code = -ENOSPC_;
    }
    int c = sys_close(fd);
    if (!code && c < 0)
        code = c;
    sys_fslog(FSLOG_WRITE, code);
    if (code < 0)
        put_err(code);
    else
        put("OK");
}

static void cmd_simple(unsigned op, int which, char *arg)
{
    while (*arg == ' ')
        ++arg;
    char *cursor = arg;
    char *first = word(&cursor);
    if (!first || !*first || *cursor) {
        sys_fslog(op, -EINVAL_);
        put("EINVAL");
        return;
    }
    int rc;
    if (which == 0)
        rc = sys_utime(first);
    else if (which == 1)
        rc = sys_mkdir(first);
    else if (which == 2)
        rc = sys_unlink(first);
    else if (which == 3)
        rc = sys_rmdir(first);
    else
        rc = sys_chdir(first);
    sys_fslog(op, rc);
    if (rc < 0)
        put_err(rc);
    else
        put("OK");
}

static void cmd_mount(char *arg)
{
    if (!*arg) {
        int rc = sys_mount("", cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
        return;
    }
    while (*arg == ' ')
        ++arg;
    char *cursor = arg;
    char *first = word(&cursor);
    if (!first || !*first || *cursor) {
        sys_fslog(FSLOG_MOUNT, -EINVAL_);
        put("EINVAL");
        return;
    }
    int rc = sys_mount(first, cbuf, sizeof cbuf);
    sys_fslog(FSLOG_MOUNT, rc);
    if (rc < 0)
        put_err(rc);
    else
        put("OK");
}

static void cmd_umount(char *arg)
{
    int rc;
    if (!str_eq(arg, "/sd"))
        rc = -EINVAL_;
    else
        rc = sys_umount("/sd");
    sys_fslog(FSLOG_UMOUNT, rc);
    if (rc < 0)
        put_err(rc);
    else
        put("OK");
}

static void cmd_copy(char *arg, int move)
{
    while (*arg == ' ')
        ++arg;
    char *cursor = arg;
    char *first = word(&cursor);
    if (!first || !*first) {
        sys_fslog(move ? FSLOG_MV : FSLOG_CP, -EINVAL_);
        put("EINVAL");
        return;
    }
    char *second = word(&cursor);
    if (!second || !*second || *cursor) {
        sys_fslog(move ? FSLOG_MV : FSLOG_CP, -EINVAL_);
        put("EINVAL");
        return;
    }
    int rc = sys_move(first, second, move);
    sys_fslog(move ? FSLOG_MV : FSLOG_CP, rc);
    if (rc == 0)
        put("OK");
    else if (rc == 1)
        put("queued: jobs");
    else if (rc == 2)
        put("copied, source retained");
    else
        put_err(rc);
}

static const char *after_header(const char *s)
{
    while (*s && *s != '\n')
        ++s;
    return *s ? s + 1 : "";
}

static void append_lines(char *dst, unsigned *used, unsigned cap, const char *prefix,
                         const char *src)
{
    while (*src) {
        const char *end = src;
        while (*end && *end != '\n')
            ++end;
        if (end > src) {
            // Leave room for the two-byte prefix, newline and terminator.
            if (*used + (unsigned)(end - src) + 4 > cap)
                return;
            append_text(dst, used, cap, prefix);
            for (; src < end; ++src)
                append_char(dst, used, cap, *src);
            append_char(dst, used, cap, '\n');
        }
        if (*end == '\n')
            ++end;
        src = end;
    }
}

static int sys_cpu(void)
{
    return (int)svc3(SYS_CPU, (uint32_t)(uintptr_t)cbuf, sizeof cbuf, 0);
}

static void do_top(void)
{
    unsigned used = 0;
    top_out[0] = 0;
    int rc = read_all("/proc/uptime", top_tmp, sizeof top_tmp);
    if (rc < 0) {
        put_err(rc);
        return;
    }
    append_text(top_out, &used, OUT_CAP, "top ");
    append_text(top_out, &used, OUT_CAP, top_tmp);
    append_char(top_out, &used, OUT_CAP, '\n');
    if (sys_tty() == 0 && sys_cpu() >= 0) {
        for (char *p = cbuf; *p && *p != '\n'; ++p)
            append_char(top_out, &used, OUT_CAP, *p);
        append_char(top_out, &used, OUT_CAP, '\n');
    }
    rc = read_all("/proc/meminfo", top_tmp, sizeof top_tmp);
    if (rc >= 0) {
        append_text(top_out, &used, OUT_CAP, "mem ");
        for (char *q = top_tmp; *q; ++q)
            append_char(top_out, &used, OUT_CAP, *q == '\n' ? ' ' : *q);
        append_char(top_out, &used, OUT_CAP, '\n');
    }
    if (!sys_procs(top_tmp, sizeof top_tmp)) {
        append_lines(top_out, &used, OUT_CAP, "p ", after_header(top_tmp));
    }
    if (read_all("/proc/tasks", top_tmp, sizeof top_tmp) >= 0) {
        append_lines(top_out, &used, OUT_CAP, "t ", after_header(top_tmp));
    }
    while (used && top_out[used - 1] == '\n')
        top_out[--used] = 0;
    put(top_out);
}

static void run_line(char *cmd)
{
    char *arg = cmd;
    while (*arg && *arg != ' ')
        ++arg;
    if (*arg)
        *arg++ = 0;

    if (str_eq(cmd, "run")) {
        do_run(arg);
    } else if (str_eq(cmd, "help")) {
        put("tty clear dmesg ping [host] uname uptime free ps procs stop/start lcd|net "
            "ls cd pwd mkdir touch cat write cp mv rm rmdir mount umount jobs echo run "
            "light 1..100 net gsm get NAME shutdown top df lsblk cpu");
    } else if (str_eq(cmd, "dmesg") || str_eq(cmd, "logs")) {
        int rc = sys_klog(arg, cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "cat") && str_eq(arg, "/proc/kmsg")) {
        int rc = sys_klog("", cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "clear")) {
        put("\033[2J\033[H");
    } else if (str_eq(cmd, "ping")) {
        int rc;
        if (str_eq(arg, "status"))
            rc = sys_net(NET_OP_PING_STATUS, 0, cbuf, sizeof cbuf);
        else
            rc = sys_net(NET_OP_PING, arg, cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "tty")) {
        put(sys_tty() == 0 ? "tty1" : "remote");
    } else if (str_eq(cmd, "uname")) {
        int rc = read_all("/proc/version", cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "uptime")) {
        int rc = read_all("/proc/uptime", cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "free")) {
        int rc = read_all("/proc/meminfo", cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "ps")) {
        int rc = read_all("/proc/tasks", cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "cpu")) {
        int rc = sys_cpu();
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "procs")) {
        int rc = sys_procs(cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "stop") || str_eq(cmd, "start")) {
        int rc = sys_task(str_eq(cmd, "stop") ? TASK_OP_STOP : TASK_OP_START, arg);
        if (rc < 0)
            put_err(rc);
        else
            put("OK");
    } else if (str_eq(cmd, "echo")) {
        put(arg);
    } else if (str_eq(cmd, "pwd")) {
        int rc = sys_getcwd(cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "ls")) {
        cmd_ls(arg);
    } else if (str_eq(cmd, "cat")) {
        cmd_cat(arg);
    } else if (str_eq(cmd, "write")) {
        cmd_write(arg);
    } else if (str_eq(cmd, "touch")) {
        cmd_simple(FSLOG_TOUCH, 0, arg);
    } else if (str_eq(cmd, "mkdir")) {
        cmd_simple(FSLOG_MKDIR, 1, arg);
    } else if (str_eq(cmd, "rm")) {
        cmd_simple(FSLOG_RM, 2, arg);
    } else if (str_eq(cmd, "rmdir")) {
        cmd_simple(FSLOG_RMDIR, 3, arg);
    } else if (str_eq(cmd, "cd")) {
        cmd_simple(FSLOG_CD, 4, arg);
    } else if (str_eq(cmd, "df") || str_eq(cmd, "lsblk")) {
        int blocks = str_eq(cmd, "lsblk");
        if (*arg && (blocks || !str_eq(arg, "-h"))) {
            put_err(-EINVAL_);
            return;
        }
        int rc = svc3(SYS_DISKS, (uint32_t)(uintptr_t)cbuf, sizeof cbuf, blocks ? 2 : !!*arg);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "mount")) {
        cmd_mount(arg);
    } else if (str_eq(cmd, "umount")) {
        cmd_umount(arg);
    } else if (str_eq(cmd, "jobs")) {
        int rc = sys_job(cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "cp")) {
        cmd_copy(arg, 0);
    } else if (str_eq(cmd, "mv")) {
        cmd_copy(arg, 1);
    } else if (str_eq(cmd, "light")) {
        cmd_light(arg);
    } else if (str_eq(cmd, "net")) {
        int rc = sys_net(NET_OP_INFO, 0, cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "get")) {
        int rc = sys_net(NET_OP_GET, arg, cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "gsm")) {
        int rc = sys_net(NET_OP_GSM, arg, cbuf, sizeof cbuf);
        if (rc < 0)
            put_err(rc);
        else
            put(cbuf);
    } else if (str_eq(cmd, "shutdown")) {
        int rc = sys_shutdown();
        if (rc < 0)
            put_err(rc);
        else
            put("power off");
    } else if (str_eq(cmd, "top")) {
        do_top();
    } else {
        sys_fslog(FSLOG_UNKNOWN, -ENOENT_);
        put("ENOENT: help");
    }
}

__attribute__((noreturn)) void _start(void)
{
    for (;;) {
        unsigned used = 0;
        for (;;) {
            char c = 0;
            int n = sys_read(0, &c, 1);
            if (n == 1) {
                if (c == '\n')
                    break;
                if (c != '\r' && used + 1 < sizeof line)
                    line[used++] = c;
            }
        }
        line[used] = 0;
        run_line(line);
    }
}
