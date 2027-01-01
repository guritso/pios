/* The resident applet ELF. Every name runs in its own USR-mode process. */
#ifdef PIOS_COREUTILS
#define CLI_VERSION "1.0.1"
#include "cli.h"
#include "pios/bin.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);
#endif
#include "pkg_cli.h"
#include "env.h"
#include "pios/account.h"
#include "pios/service.h"
#include "pios/display.h"
#include "pios/light.h"
#include "pios/vibrator.h"
#include "pios/tty.h"
#include "pios/clock.h"
#include "pios/audio.h"
#include "pios/sim.h"

static char cbuf[OUT_CAP], pbuf[PROC_PATH], abuf[PROC_PATH];
static char top_out[OUT_CAP], top_tmp[OUT_CAP];
static int success = 1;

/* A legacy framed request has historically returned a textual ACK.
 * Normal shells and redirected output report success solely by status. */
static void mutation_ok(void)
{
#ifndef PIOS_PAN
    int tty = sys_tty();
    if (tty >= TTY_REMOTE && !tty_vt_number(tty) &&
        svc3(SYS_FDTYPE, 1, 0, 0) == FD_CONSOLE &&
        sys_ioctl(1, TIOCGPTY, 0) != 1)
        put("OK");
#endif
}

static void fail(int rc)
{
    success = 0;
    put_err(rc);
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

static void cmd_keylight(int argc, char **argv)
{
    if (argc == 2 || (argc == 3 && str_eq(argv[2], "status"))) {
        int rc = svc3(SYS_LIGHT, LIGHT_KEYPAD_READ, 0, 0);
        if (rc < 0) { fail(rc); return; }
        if (!rc) put("keylight off\n");
        else { put("keylight on, level "); put_uint((unsigned)rc); put("\n"); }
        return;
    }
    unsigned level;
    if (argc != 3) { fail(-EINVAL_); return; }
    if (str_eq(argv[2], "off")) level = 0;
    else if (str_eq(argv[2], "on")) level = KEYLIGHT_STOCK_LEVEL;
    else if (!*argv[2] || !parse_u32(argv[2], &level) || level > KEYLIGHT_STOCK_LEVEL) {
        fail(-EINVAL_);
        return;
    }
    int rc = svc3(SYS_LIGHT, LIGHT_KEYPAD_WRITE, level, 0);
    if (rc < 0) fail(rc); else mutation_ok();
}

static void cmd_light(const char *arg)
{
    unsigned n = 0;
    for (const char *p = arg; *p; ++p) {
        if (*p < '0' || *p > '9') {
            fail(-EINVAL_);
            return;
        }
        n = n * 10 + (unsigned)(*p - '0');
        if (n > 100) {
            fail(-EINVAL_);
            return;
        }
    }
    if (!n) {
        fail(-EINVAL_);
        return;
    }
    int rc = sys_light(n);
    if (rc < 0)
        fail(rc);
    else
        mutation_ok();
}

static int write_bytes(const char *s, unsigned n);
static int stream_copy(int fd);

static int stream_output(void)
{
    int fd = svc3(SYS_FDTYPE, 1, 0, 0);
    return fd == FD_PIPE || fd == FD_FAT || sys_ioctl(1, TIOCGPTY, 0) == 1 ||
           (fd == FD_CONSOLE && tty_vt_number(sys_tty()));
}

static int print_dir_name(const char *name, unsigned len, int raw)
{
    if (raw) return write_bytes(name, len);
    unsigned start = 0;
    const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < len; ++i) {
        unsigned char c = name[i];
        if (c >= 32 && c < 127) continue;
        int rc = write_bytes(name + start, i - start);
        char esc[] = {'\\', 'x', hex[c >> 4], hex[c & 15]};
        if (!rc) rc = write_bytes(esc, sizeof esc);
        if (rc) return rc;
        start = i + 1;
    }
    return write_bytes(name + start, len - start);
}

static void cmd_ls(int argc, char **argv)
{
    int all = argc > 1 && str_eq(argv[1], "--all");
    int first_arg = 1 + all;
    int has_offset = argc > first_arg + 1;
    int stream = all || (!has_offset && stream_output());
    const char *first = argc > first_arg ? argv[first_arg] : "";
    const char *offset_arg = has_offset ? argv[first_arg + 1] : "";
    if (argc > 3 || (all && has_offset) || sys_getcwd(pbuf, sizeof pbuf) < 0 || !shell_canon(pbuf, first, abuf)) {
        sys_fslog(FSLOG_LS, -EINVAL_);
        fail(-EINVAL_);
        return;
    }
    /* Never hard-code a subset of mounts in the compact console renderer. */
    int root_compact = !stream && str_eq(abuf,"/");
    char separator = root_compact || str_eq(abuf, "/proc") ? ' ' : '\n';
    unsigned offset = 0;
    if (!parse_u32(offset_arg, &offset)) {
        sys_fslog(FSLOG_LS, -EINVAL_);
        fail(-EINVAL_);
        return;
    }
    int fd = sys_open(abuf, O_RDONLY | O_DIRECTORY);
    if (fd < 0) {
        sys_fslog(FSLOG_LS, fd);
        fail(fd);
        return;
    }
    unsigned used = 0, seen = 0;
    cbuf[0] = 0;
    int rc = 0;
    char entry[256]; /* FatFs returns at most 255 OEM bytes plus NUL. */
    int output = svc3(SYS_FDTYPE, 1, 0, 0);
    int raw = output == FD_PIPE || output == FD_FAT;
    for (;;) {
        int kind = stream ? sys_getdents_full(fd, entry, sizeof entry)
                          : sys_getdents(fd, pbuf, sizeof pbuf);
        const char *name = stream ? entry : pbuf;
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
        unsigned slen = text_len(name);
        if (stream) {
            rc = print_dir_name(name, slen, raw);
            if (!rc) rc = write_bytes(kind == 2 ? "/\n" : "\n", kind == 2 ? 2 : 1);
            if (rc) break;
            ++seen;
            continue;
        }
        if (used + slen + 24 >= OUT_CAP) {
            append_text(cbuf, &used, OUT_CAP, "[offset ");
            append_uint(cbuf, &used, OUT_CAP, seen);
            append_char(cbuf, &used, OUT_CAP, ']');
            break;
        }
        if (root_compact) append_char(cbuf,&used,OUT_CAP,'/');
        for (unsigned i = 0; i < slen; ++i)
            append_char(cbuf, &used, OUT_CAP, pbuf[i]);
        if (!root_compact && kind == 2)
            append_char(cbuf, &used, OUT_CAP, '/');
        append_char(cbuf, &used, OUT_CAP, separator);
        ++seen;
    }
    int closed = sys_close(fd);
    if (!rc && closed < 0) rc = closed;
    if (rc < 0) {
        sys_fslog(FSLOG_LS, rc);
        fail(rc);
        return;
    }
    if (stream) {
        if (!seen && !raw && output == FD_CONSOLE && !all && !has_offset)
            put("..\n");
        return;
    }
    if (used && cbuf[used - 1] == separator) {
        --used;
        cbuf[used] = 0;
    }
    if (!used) {
        if (!has_offset && !seen && !all && output == FD_CONSOLE) put("..");
        else if (has_offset || all) put("(empty)");
    }
    else
        put(cbuf);
}

static void cmd_cat(int argc, char **argv)
{
    const char *first = argc > 1 ? argv[1] : "";
    const char *offset_arg = argc > 2 ? argv[2] : "";
    if (argc > 3 || !*first) {
        sys_fslog(FSLOG_CAT, -EINVAL_);
        fail(-EINVAL_);
        return;
    }
    unsigned offset = 0;
    if (!parse_u32(offset_arg, &offset)) {
        sys_fslog(FSLOG_CAT, -EINVAL_);
        fail(-EINVAL_);
        return;
    }
    int fd = sys_open(first, O_RDONLY);
    if (fd < 0) {
        sys_fslog(FSLOG_CAT, fd);
        fail(fd);
        return;
    }
    long end = sys_lseek(fd, 0, SEEK_END_);
    if (end < 0) {
        sys_close(fd);
        sys_fslog(FSLOG_CAT, (int)end);
        fail((int)end);
        return;
    }
    unsigned size = (unsigned)end;
    if (offset > size) {
        sys_close(fd);
        sys_fslog(FSLOG_CAT, -EINVAL_);
        fail(-EINVAL_);
        return;
    }
    long pos = sys_lseek(fd, (int)offset, SEEK_SET_);
    if (pos < 0) {
        sys_close(fd);
        sys_fslog(FSLOG_CAT, (int)pos);
        fail((int)pos);
        return;
    }
    if (stream_output()) {
        int rc = stream_copy(fd);
        int closed = sys_close(fd);
        if (rc >= 0 && closed < 0) rc = closed;
        if (rc < 0) { sys_fslog(FSLOG_CAT, rc); fail(rc); }
        return;
    }
    int n = sys_read(fd, cbuf, OUT_CAP - 24);
    int close_rc = sys_close(fd);
    if (n < 0 || close_rc < 0) {
        int err = n < 0 ? n : close_rc;
        sys_fslog(FSLOG_CAT, err);
        fail(err);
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

static void cmd_write(int argc, char **argv)
{
    const char *first = argc > 1 ? argv[1] : "";
    unsigned len = 0;
    for (int i = 2; i < argc; i++) len += text_len(argv[i]) + (i > 2);
    if (!*first || len >= sizeof cbuf) {
        int rc = !*first ? -EINVAL_ : -E2BIG_;
        sys_fslog(FSLOG_WRITE, rc);
        fail(rc);
        return;
    }
    unsigned used = 0;
    cbuf[0] = 0;
    for (int i = 2; i < argc; i++) {
        if (i > 2) append_char(cbuf, &used, sizeof cbuf, ' ');
        append_text(cbuf, &used, sizeof cbuf, argv[i]);
    }
    int fd = sys_open(first, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        sys_fslog(FSLOG_WRITE, fd);
        fail(fd);
        return;
    }
    int code = 0;
    if (len) {
        int w = sys_write(fd, cbuf, len);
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
        fail(code);
    else
        mutation_ok();
}

static void cmd_simple(unsigned op, int which, int argc, const char *first)
{
    if (argc != 2 || !*first) {
        sys_fslog(op, -EINVAL_);
        fail(-EINVAL_);
        return;
    }
    int rc;
    if (which == 0)
        rc = sys_utime(first);
    else if (which == 1)
        rc = sys_mkdir(first);
    else if (which == 2)
        rc = sys_unlink(first);
    else
        rc = sys_rmdir(first);
    sys_fslog(op, rc);
    if (rc < 0)
        fail(rc);
    else
        mutation_ok();
}

static void cmd_mount(int argc, const char *first, const char *second)
{
    if (argc == 1) {
        int rc = sys_mount("", cbuf, sizeof cbuf);
        if (rc < 0)
            fail(rc);
        else
            put(cbuf);
        return;
    }
    if (argc == 2 && (str_eq(first, "-a") || str_eq(first, "--all"))) {
        int rc = (int)svc3(SYS_FSTAB, 0, 0, 0);
        sys_fslog(FSLOG_MOUNT, rc);
        if (rc < 0) fail(rc); else mutation_ok();
        return;
    }
    if (argc == 3 && str_eq(first,"/tmp") && str_eq(second,"sd")) {
        int rc=(int)svc3(SYS_TMP_SD,0,0,0);
        sys_fslog(FSLOG_MOUNT,rc > 0 ? 0 : rc);
        if (rc < 0) fail(rc);
        else if (rc > 0) put("pending: SD scan");
        else mutation_ok();
        return;
    }
    if (argc != 2 || !*first) {
        sys_fslog(FSLOG_MOUNT, -EINVAL_);
        fail(-EINVAL_);
        return;
    }
    int rc = sys_mount(first, cbuf, sizeof cbuf);
    sys_fslog(FSLOG_MOUNT, rc);
    if (rc < 0)
        fail(rc);
    else
        mutation_ok();
}

static void cmd_umount(const char *arg)
{
    int rc=sys_umount(arg);
    sys_fslog(FSLOG_UMOUNT, rc);
    if (rc < 0)
        fail(rc);
    else
        mutation_ok();
}

static void cmd_copy(int argc, char **argv, int move)
{
    if (argc != 3 || !*argv[1] || !*argv[2]) {
        sys_fslog(move ? FSLOG_MV : FSLOG_CP, -EINVAL_);
        fail(-EINVAL_);
        return;
    }
    const char *first = argv[1], *second = argv[2];
    int rc = sys_move(first, second, move);
    sys_fslog(move ? FSLOG_MV : FSLOG_CP, rc);
    if (rc == 0)
        mutation_ok();
    else if (rc == 1)
        put("queued: jobs");
    else if (rc == 2)
        put("copied, source retained");
    else
        fail(rc);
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
        fail(rc);
        return;
    }
    append_text(top_out, &used, OUT_CAP, "top ");
    append_text(top_out, &used, OUT_CAP, top_tmp);
    append_char(top_out, &used, OUT_CAP, '\n');
    if ((sys_tty() == 0 || sys_ioctl(1, TIOCGPTY, 0) == 1) && sys_cpu() >= 0) {
        for (char *p = cbuf; *p && *p != '\n'; ++p)
            append_char(top_out, &used, OUT_CAP, *p);
        append_char(top_out, &used, OUT_CAP, '\n');
    }
    rc = (int)svc3(SYS_RAM, (uint32_t)(uintptr_t)cbuf, sizeof cbuf, 0);
    if (rc >= 0) {
        append_text(top_out, &used, OUT_CAP, cbuf);
        append_char(top_out, &used, OUT_CAP, '\n');
    } else if (rc == -ENOSYS_ && read_all("/proc/meminfo", top_tmp, sizeof top_tmp) >= 0) {
        append_text(top_out, &used, OUT_CAP, "mem ");
        for (char *q = top_tmp; *q; ++q)
            append_char(top_out, &used, OUT_CAP, *q == '\n' ? ' ' : *q);
        append_char(top_out, &used, OUT_CAP, '\n');
    }
    if (svc3(SYS_SWAP, SWAP_OP_STATUS, (uint32_t)(uintptr_t)cbuf, sizeof cbuf) >= 0) {
        append_text(top_out, &used, OUT_CAP, cbuf);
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


#include "cli.h"
#include "applet_help.h"
#include "filters.h"

#ifdef PIOS_NOR_BOOT
static void dmesg_previous(void)
{
    for (unsigned i=0;;i++) {
        char arg[24]="@previous:";
        unsigned n=10;
        append_uint(arg,&n,sizeof arg,i);
        int rc=sys_klog(arg,cbuf,sizeof cbuf);
        if (rc==-ENODATA_ && i) return;
        if (rc<0) { fail(rc); return; }
        rc=write_bytes(cbuf,text_len(cbuf));
        if (!rc) rc=write_bytes("\n",1);
        if (rc) { fail(rc); return; }
    }
}

#endif

static void dmesg_records(unsigned skip, unsigned filed, int after_file)
{
    unsigned serial, count, missed = 0;
    int rc = sys_klog("@snapshot", cbuf, sizeof cbuf);
    if (rc < 0) { fail(rc); return; }
    char *end = cbuf;
    while (*end && *end != ' ') end++;
    if (!*end) { fail(-EIO_); return; }
    *end++ = 0;
    if (!parse_u32(cbuf, &serial) || !parse_u32(end, &count)) { fail(-EIO_); return; }
    if (after_file && filed - serial <= count) {
        count -= filed - serial;
        serial = filed;
    }
    if (skip > count) skip = count;
    for (unsigned i = 0; i < count - skip; i++) {
        char arg[20] = "@record:";
        unsigned used = 8;
        append_uint(arg, &used, sizeof arg, serial + i);
        rc = sys_klog(arg, cbuf, sizeof cbuf);
        if (rc == -EAGAIN_) { missed++; continue; }
        if (rc < 0) { fail(rc); return; }
        rc = write_bytes(cbuf, text_len(cbuf));
        if (!rc) rc = write_bytes("\n", 1);
        if (rc) { fail(rc); return; }
    }
    if (missed) {
        success = 0;
        err_text("dmesg: records overwritten during read\n");
    }
}
static void dmesg_stream(unsigned skip) { dmesg_records(skip, 0, 0); }

static void dmesg_all(void)
{
#ifdef PIOS_NOR_BOOT
    /* An open reader makes the kernel keep new lines in RAM and postpones
     * rotation, so the file and the serial below describe the same point. */
    int fd = sys_open("/var/log/kernel.log", O_RDONLY);
    if (fd >= 0) {
        unsigned filed = 0;
        int rc = sys_klog("@filed", cbuf, sizeof cbuf);
        if (rc >= 0 && !parse_u32(cbuf, &filed)) rc = -EIO_;
        if (rc >= 0) {
            int old = sys_open("/var/log/kernel.log.1", O_RDONLY);
            if (old >= 0) {
                rc = stream_copy(old);
                sys_close(old);
            }
        }
        if (rc >= 0) rc = stream_copy(fd);
        if (rc < 0) fail(rc);
        else dmesg_records(0, filed, 1);
        sys_close(fd);
        return;
    }
#endif
    dmesg_stream(0);
}
#include "monitor.h"

static const char *basename(const char *s)
{
    const char *name = s;
    for (; *s; s++) if (*s == '/') name = s + 1;
    return name;
}

static void display(int rc)
{
    if (rc < 0) fail(rc); else put(cbuf);
}

static void cmd_network(enum applet app, int argc, char **argv)
{
    const char *arg = argc > 1 ? argv[1] : "";
    unsigned op;
    if (app == APP_net) {
        if (argc == 1) op = NET_OP_INFO;
        else if (argc == 3 && str_eq(argv[1], "speedtest")) {
            op = NET_OP_SPEEDTEST;
            arg = argv[2];
        } else { put("net [speedtest URL]; Ctrl+C cancels a foreground request"); success = 0; return; }
    } else {
        if (argc > 2) { fail(-EINVAL_); return; }
        if (app == APP_ping && str_eq(arg, "status")) {
            put("ping [host] (waits for the result)");
            success = 0;
            return;
        }
        op = app == APP_ping ? NET_OP_PING : app == APP_get ? NET_OP_GET : NET_OP_GSM;
    }
    int rc = sys_net(op, arg, cbuf, sizeof cbuf);
    if (rc >= 0 && op != NET_OP_INFO) {
        /* The child owns its ticket and waits in the kernel. SIGINT closes
         * the child and releases its request; the shell never owns the ID. */
        char id[9];
        if (text_len(cbuf) != sizeof "queued 00000000" - 1) {
            fail(-EIO_);
            return;
        }
        copy_str(id, cbuf + sizeof "queued " - 1);
        rc = sys_net(NET_OP_WAIT, id, cbuf, sizeof cbuf);
    }
    display(rc);
}

#ifdef PIOS_PAN
#include "service_user.h"
static void service_call(const char *name, unsigned op)
{
    int rc = (int)svc4(SYS_SERVICE, op, (uint32_t)(uintptr_t)name,
                       (uint32_t)(uintptr_t)cbuf, sizeof cbuf);
    if (rc == -EPERM_) {
        put("EPERM: use tty1");
        success = 0;
        return;
    }
    display(rc);
}

static void cmd_service(int argc, char **argv)
{
    if(argc==2&&str_eq(argv[1],"--reload")) {
        int rc=svc3(SYS_SERVICE,SERVICE_USER_RELOAD,0,0);
        if(rc<0)fail(rc);
        return;
    }
    if (argc == 2 && str_eq(argv[1], "--status-all")) {
        int newline = stream_output();
        for (unsigned cursor = 0; ; cursor++) {
            int rc = (int)svc4(SYS_SERVICE, SERVICE_LIST_ENTRY, cursor,
                               (uint32_t)(uintptr_t)cbuf, sizeof cbuf);
            if (rc == -EINVAL_ && !cursor) { service_call("", SERVICE_LIST); return; }
            if (rc < 0) { fail(rc); return; }
            if (!rc) return;
            if (cursor && !newline) put("\n");
            rc = write_bytes(cbuf, text_len(cbuf));
            if (!rc && newline) rc = write_bytes("\n", 1);
            if (rc) { fail(rc); return; }
        }
    }
    if (argc != 3) { fail(-EINVAL_); return; }
    const char *action = argv[2];
    if(str_eq(action,"enable")||str_eq(action,"disable")){
        int rc=unit_enable(argv[1],str_eq(action,"enable"));
        if(rc)fail(rc);
        else svc3(SYS_SERVICE,SERVICE_USER_RELOAD,0,0);
        return;
    }
    unsigned op;
    if (str_eq(action, "status")) op = SERVICE_STATUS;
    else if (str_eq(action, "start")) op = SERVICE_START;
    else if (str_eq(action, "stop")) op = SERVICE_STOP;
    else if (str_eq(action, "restart")) op = SERVICE_RESTART;
    else { fail(-EINVAL_); return; }
    int rc=(int)svc4(SYS_SERVICE,op,(uintptr_t)argv[1],(uintptr_t)cbuf,sizeof cbuf);
    if(rc==-ENOENT_&&!unit_exists(argv[1],UNIT_EXT)){
        if(op==SERVICE_STATUS){put(argv[1]);put(" inactive");return;}
        struct service_unit_request req={.action=op};
        copy_str(req.name,argv[1]);
        rc=svc4(SYS_SERVICE,SERVICE_USER_QUEUE,(uintptr_t)&req,(uintptr_t)cbuf,sizeof cbuf);
    }
    if(rc==-EPERM_){put("EPERM: use tty1");success=0;return;}
    display(rc);
}

#endif
#ifdef PIOS_PAN
static unsigned cm[36];
static int cm_call(unsigned op)
{
    cm[0]=op;
    int rc=(int)svc3(SYS_CM4_SOCKET,(unsigned)(uintptr_t)cm,0,0);
    if (rc) return rc;
    for (unsigned i=0;i<500;i++) {
        cm[0]=0;
        rc=(int)svc3(SYS_CM4_SOCKET,(unsigned)(uintptr_t)cm,0,0);
        if (rc!=-EAGAIN_) return rc ? rc : (int)cm[0];
        svc3(SYS_SLEEP_MS,10,0,0);
    }
    return -EIO_;
}

static void cm_test(int argc,char **argv)
{
    unsigned len=0;
    if (argc==3) while (argv[2][len]) len++;
    if (argc!=3 || len>=96) { fail(-EINVAL_); return; }
    char *b=(char *)(cm+4);
    int dns=str_eq(argv[1],"resolve");
    if (dns) copy_str(b,argv[2]);
    else {
        if (!parse_u32(argv[2],&cm[3]) || !cm[3] || cm[3]>65535) { fail(-EINVAL_); return; }
        cm[2]=0; /* gateway */
    }
    int rc=cm_call(dns?1:str_eq(argv[1],"tcp")?2:3);
    for (unsigned i=0;rc==1 && i<300;i++) {
        svc3(SYS_SLEEP_MS,30,0,0);
        rc=cm_call(7);
    }
    if (rc!=2) { fail(rc<0?rc:-EIO_); return; }
    if (dns) {
        for (unsigned i=0;i<4;i++) {
            if (i) put(".");
            put_uint((cm[2]>>(8*i))&255);
        }
        put("\n");
    } else {
        int http=str_eq(argv[1],"tcp") && cm[3]==8080;
        int query=str_eq(argv[1],"udp") && cm[3]==53;
        static const char head[]="HEAD /speedtest-1m.bin HTTP/1.0\r\n\r\n";
        static const char q[]="\x31\x72\x01\0\0\x01\0\0\0\0\0\0\x07""example\x03""com\0\0\x01\0\x01";
        const char *data=http?head:query?q:"PiOS-M4";
        cm[2]=http?sizeof head-1:query?sizeof q-1:7;
        for (unsigned i=0;i<cm[2];i++) b[i]=data[i];
        rc=cm_call(4);
        unsigned got=0, want=http?12:query?2:7;
        const char *expect=http?"HTTP/1.0 200":query?q:"PiOS-M4";
        for (unsigned i=0;rc==2 && i<250 && got<want;i++) {
            svc3(SYS_SLEEP_MS,20,0,0);
            rc=cm_call(5);
            if (query && cm[2] && (cm[2]<12 || !(b[2]&128) || (b[3]&15))) {
                fail(-EIO_); return;
            }
            for (unsigned j=0;j<cm[2] && got<want;j++)
                if (b[j]!=expect[got++]) { fail(-EIO_); return; }
        }
        if (got!=want) { fail(-EIO_); return; }
        put(http?"CM4 HTTP 200\n":query?"CM4 UDP DNS OK\n":"CM4 echo OK\n");
    }
    if (cm_call(6)) fail(-EIO_);
}
#endif
static void cmd_bt(int argc, char **argv)
{
    const char *verb = argc > 1 ? argv[1] : "status";
    unsigned op, index = 0;
#ifdef PIOS_PAN
    if (str_eq(verb,"resolve") || str_eq(verb,"tcp") || str_eq(verb,"udp")) { cm_test(argc,argv); return; }
    if (argc == 2 && (str_eq(verb, "on") || str_eq(verb, "off"))) {
        service_call("bluetooth", str_eq(verb, "on") ? SERVICE_START : SERVICE_STOP);
        return;
    }
#endif
    if (str_eq(verb,"fallback")) {
        if (argc==2) op=BT_OP_FALLBACK;
        else if (argc==3 && (str_eq(argv[2],"on") || str_eq(argv[2],"off"))) {
            op=BT_OP_FALLBACK_SET;
            index=str_eq(argv[2],"on") ? 1 : 0;
        } else { fail(-EINVAL_); return; }
    } else if (str_eq(verb,"audio") && argc<=3) {
        if(argc==2 || str_eq(argv[2],"status"))op=BT_OP_AUDIO_STATUS;
        else if(str_eq(argv[2],"on"))op=BT_OP_AUDIO_ON;
        else if(str_eq(argv[2],"off"))op=BT_OP_AUDIO_OFF;
        else {fail(-EINVAL_);return;}
    } else if (argc == 3 && str_eq(verb, "scan") && str_eq(argv[2], "stop"))
        op = BT_OP_SCAN_STOP;
    else if (argc == 3 && (str_eq(verb, "connect") || str_eq(verb, "forget")) &&
             (argv[2][0] == 'p' || argv[2][0] == 'P')) {
        if (!parse_u32(argv[2]+1, &index) || !index) { fail(-EINVAL_); return; }
        op = str_eq(verb, "connect") ? BT_OP_SAVED_CONNECT : BT_OP_SAVED_FORGET;
    } else if (argc == 3 && (str_eq(verb, "pair") || str_eq(verb, "connect"))) {
        if (!parse_u32(argv[2], &index) || !index) { fail(-EINVAL_); return; }
        op = str_eq(verb, "pair") ? BT_OP_PAIR : BT_OP_CONNECT;
    } else if (argc > 2) { fail(-EINVAL_); return; }
    else if (str_eq(verb, "status")) op = BT_OP_STATUS;
    else if (str_eq(verb, "scan")) op = BT_OP_SCAN;
    else if (str_eq(verb, "list")) op = BT_OP_LIST;
    else if (str_eq(verb, "paired")) op = BT_OP_PAIRED;
    else if (str_eq(verb, "forget")) op = BT_OP_FORGET;
    else if (str_eq(verb, "cm4")) op = BT_OP_CM4;
    else if (str_eq(verb, "stats")) op = BT_OP_STATS;
    else if (str_eq(verb, "radio")) op = BT_OP_RADIO;
    else if (str_eq(verb, "hwregs")) op = BT_OP_HWREGS;
    else if (str_eq(verb, "regs")) op = BT_OP_REGS;
    else if (str_eq(verb, "reconnect") || str_eq(verb, "connect")) op = BT_OP_RECONNECT;
    else if (str_eq(verb, "pause") || str_eq(verb, "disconnect")) op = BT_OP_PAUSE;
    else if (str_eq(verb, "resume")) op = BT_OP_RESUME;
    else { put("Use bt --help"); success = 0; return; }
    do {
        if (op == BT_OP_LIST || op == BT_OP_PAIRED) index++;
        cbuf[0] = 0;
        int rc = (int)svc4(SYS_BT, op, (uint32_t)(uintptr_t)cbuf, sizeof cbuf, index);
        if (rc == -ENOENT_ && op == BT_OP_PAIRED) {
            if (index == 1) put("No saved devices");
            return;
        }
        if (rc == -ENOENT_ && op == BT_OP_LIST) {
            if (index == 1) put("No devices. Use bt scan");
            return;
        }
        if (rc == -EPERM_) { put("EPERM: local console required"); success = 0; return; }
        if (rc == -EBUSY_) {
            put(op == BT_OP_SCAN ? "EBUSY: bt status\nIf linked: bt disconnect" : "EBUSY: check bt status");
            success = 0;
            return;
        }
        if (rc < 0 || *cbuf) display(rc);
        else put(op == BT_OP_PAUSE ? "Pause requested" : "Reconnect requested");
        if (rc < 0 || (op != BT_OP_LIST && op != BT_OP_PAIRED)) return;
        put("\n");
    } while (1);
}

static int suffix_eq(const char *a, const char *lower)
{
    while (*a && *lower) {
        unsigned char c = (unsigned char)*a++;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != (unsigned char)*lower++) return 0;
    }
    return !*a && !*lower;
}

/* Bare numbers and K/KB/KiB mean KiB; M/MB/MiB mean MiB. */
static int swap_size(const char *arg, unsigned *kib)
{
    unsigned n = 0;
    if (*arg < '0' || *arg > '9') return 0;
    do {
        if (n > 819u || (n == 819u && *arg > '2')) return 0;
        n = n * 10u + (unsigned)(*arg++ - '0');
    } while (*arg >= '0' && *arg <= '9');
    if (suffix_eq(arg, "m") || suffix_eq(arg, "mb") || suffix_eq(arg, "mib"))
        n *= 1024u;
    else if (*arg && !suffix_eq(arg, "k") && !suffix_eq(arg, "kb") && !suffix_eq(arg, "kib"))
        return 0;
    if (n < 4 || n > 8192 || n % 4) return 0;
    *kib = n;
    return 1;
}

static void cmd_swap(enum applet app, int argc, char **argv)
{
    const char *arg = argc > 1 ? argv[1] : "";
    int rc;
    if (app == APP_swapoff) {
        if (argc != 1 && (argc != 2 || !str_eq(arg, "-a"))) { fail(-EINVAL_); return; }
        rc = (int)svc3(SYS_SWAP, SWAP_OP_OFF, 0, 0);
        if (rc < 0) fail(rc); else put("Swap disabled");
        return;
    }
    if (argc == 2 && (str_eq(arg, "status") || str_eq(arg, "--show"))) {
        unsigned op = str_eq(arg, "--show") ? SWAP_OP_SHOW : SWAP_OP_STATUS;
        display((int)svc3(SYS_SWAP, op, (uint32_t)(uintptr_t)cbuf, sizeof cbuf));
        return;
    }
    if (argc == 2 && (str_eq(arg, "-a") || str_eq(arg, "--all"))) {
        rc = (int)svc3(SYS_FSTAB, 1, 0, 0);
        if (rc < 0) fail(rc); else mutation_ok();
        return;
    }
    unsigned kib;
    if (argc != 3 || !swap_size(argv[2], &kib)) { fail(-EINVAL_); return; }
    if (str_eq(arg, "ram")) {
        rc = kib > 256 ? -EINVAL_ : (int)svc3(SYS_SWAP, SWAP_OP_RAM, 0, kib);
        if (rc < 0) fail(rc); else put("Swap RAM enabled");
        return;
    }
    if (arg[0] != '/' || !shell_canon("/", arg, pbuf) ||
        (!str_eq(pbuf,"/swap") && (pbuf[1] != 's' || pbuf[2] != 'd' || pbuf[3] != '/'))) {
        fail(-EINVAL_);
        return;
    }
    rc = (int)svc3(SYS_SWAP, SWAP_OP_SD, (uint32_t)(uintptr_t)pbuf, kib);
    if (rc == -EIO_) { put("EIO: microSD; see dmesg"); success = 0; }
    else if (rc < 0) fail(rc);
    else put("Swap SD enabled");
}

#include "file_cli.h"

static int exec_path(char **args)
{
    const char *name = args[0];
    for (const char *p = name; *p; p++)
        if (*p == '/') return execve(name, args, environ);
    const char *dir = getenv("PATH");
    while (dir && *dir) {
        unsigned n = 0;
        while (dir[n] && dir[n] != ':') n++;
        if (n && n + text_len(name) + 2 <= sizeof pbuf) {
            for (unsigned i = 0; i < n; i++) pbuf[i] = dir[i];
            pbuf[n] = '/';
            copy_str(pbuf + n + 1, name);
            int rc = execve(pbuf, args, environ);
            if (rc != -ENOENT_ && rc != -ENOTDIR_) return rc;
        }
        dir += n;
        if (*dir) dir++;
    }
    return -ENOENT_;
}

static int nohup_redirect(int fd, const char *path, int flags)
{
    if (!svc3(SYS_ISATTY, fd, 0, 0)) return 0;
    int src = sys_open(path, flags);
    if (src < 0) return src;
    int rc = svc3(SYS_DUP, src, fd, 0);
    sys_close(src);
    return rc < 0 ? rc : 0;
}

#include "date_cli.h"

static int drop_account_env(const char *key,const char *value)
{
    if(str_eq(key,"PATH") && getenv(key))return 0;
    return setenv(key,value,1);
}

static void dispatch(enum applet app, int argc, char **argv, char **envp)
{
    const char *arg = argc > 1 ? argv[1] : "";
    if (app != APP_pkg && (argc == 2 || (app == APP_swapon && argc == 1)) &&
        cli_info(names[app], argc == 1 ? "--help" : arg, usage[app],
                 app != APP_ls && app != APP_df)) return;
    switch (app) {
    case APP_id:
        if (argc == 1) {
            put("uid="); put_uint(sys_getuid()); put(" gid="); put_uint(sys_getgid());
        } else if (argc == 2 && str_eq(arg, "-u")) put_uint(sys_geteuid());
        else if (argc == 2 && str_eq(arg, "-g")) put_uint(sys_getegid());
        else { fail(-EINVAL_); break; }
        put("\n");
        break;
    case APP_setpriv: {
        unsigned uid, gid;
        if (argc < 6 || !str_eq(argv[1], "--reuid") || !str_eq(argv[3], "--regid") ||
            !*argv[2] || !*argv[4] || !parse_u32(argv[2], &uid) || !parse_u32(argv[4], &gid) ||
            uid > INT32_MAX || gid > INT32_MAX) { fail(-EINVAL_); break; }
        env_init(envp);
        int old_uid = sys_getuid();
        int rc = sys_setgid(gid);
        if (!rc) rc = sys_setuid(uid);
        if (!rc && (unsigned)old_uid!=uid) rc=pios_account_environment(uid,drop_account_env);
        if (!rc) rc = exec_path(argv + 5);
        fail(rc);
        break;
    }
    case APP_nohup: {
        if (argc < 2) { fail(-EINVAL_); break; }
        env_init(envp);
        int rc = svc3(SYS_SIGACTION, SIGHUP, 1, 0);
        if (!rc) rc = nohup_redirect(0, "/dev/null", O_RDONLY);
        if (!rc) rc = nohup_redirect(1, "nohup.out", O_WRONLY | O_CREAT | O_APPEND);
        if (!rc && svc3(SYS_ISATTY, 2, 0, 0)) rc = svc3(SYS_DUP, 1, 2, 0);
        fail(rc < 0 ? rc : exec_path(argv + 1));
        break;
    }
    case APP_env: {
        env_init(envp);
        int i = 1;
        for (; i < argc; i++) {
            char *eq = argv[i];
            while (*eq && *eq != '=') eq++;
            if (!*eq) break;
            *eq++ = 0;
            int rc = setenv(argv[i], eq, 1);
            if (rc) { fail(rc); return; }
        }
        if (i < argc) fail(exec_path(argv + i));
        else for (char **v = environ; *v; v++) { put(*v); put("\n"); }
        break;
    }
#ifndef PIOS_NOR_BOOT
    case APP_head: case APP_tail:
#endif
    case APP_grep: case APP_wc:
        cmd_filter(app, argc, argv); break;
    case APP_stty: cmd_stty(argc, argv); break;
    case APP_file: cmd_file(argc, argv); break;
#ifdef PIOS_PAN
    case APP_service: cmd_service(argc, argv); break;
    case APP_serviced: env_init(envp); serviced_main(); break;
    case APP_sshd:
        if (argc == 1) service_call("sshd", SERVICE_START);
        else fail(-EINVAL_);
        break;
#endif
    case APP_audio: {
        unsigned op,value=0;
        if(argc==1||(argc==2&&str_eq(arg,"status"))){
            int fd=sys_open("/proc/audio",O_RDONLY);
            int rc=fd<0?fd:stream_copy(fd);
            if(fd>=0)sys_close(fd);
            if(rc<0)fail(rc);
            break;
        }
        if(str_eq(arg,"volume")){
            op=argc==2?AUDIO_CTL_VOLUME_GET:AUDIO_CTL_VOLUME_SET;
            if(argc>3||(argc==3&&(!*argv[2]||!parse_u32(argv[2],&value)||value>100))){fail(-EINVAL_);break;}
        }else if(str_eq(arg,"mute")){
            op=argc==2?AUDIO_CTL_MUTE_GET:AUDIO_CTL_MUTE_SET;
            if(argc>3||(argc==3&&!str_eq(argv[2],"on")&&!str_eq(argv[2],"off"))){fail(-EINVAL_);break;}
            value=argc==3&&str_eq(argv[2],"on");
        }else{fail(-EINVAL_);break;}
        int rc=svc3(SYS_AUDIO_CONTROL,op,value,0);
        if(rc<0)fail(rc);
        else if(argc==2){if(op==AUDIO_CTL_MUTE_GET)put(rc?"on\n":"off\n");else{put_uint((unsigned)rc);put("\n");}}
        else mutation_ok();
        break;
    }
    case APP_sim: {
        if(argc>2 || (*arg && !str_eq(arg,"status"))){fail(-EINVAL_);break;}
        struct pios_sim_status st;
        int rc=svc3(SYS_SIM,SIM_PROBE,(uintptr_t)&st,sizeof st);
        for(unsigned t=0;rc>=0&&st.state==SIM_PROBING&&t<1100;t++){
            svc3(SYS_SLEEP_MS,20,0,0);
            rc=svc3(SYS_SIM,SIM_STATUS,(uintptr_t)&st,sizeof st);
        }
        if(rc<0){fail(rc);break;}
        if(st.version!=SIM_STATUS_VERSION||st.slot!=1){fail(-EIO_);break;}
        static const char *const states[]={
            "not probed","probing","unsupported here","no answer",
            "invalid ATR","card present (files not confirmed)","card read",
            "I/O error","controller or card supply busy"
        };
        put("SIM 1: ");
        put(st.state<sizeof states/sizeof states[0]?states[st.state]:"unknown");
        put("\n");
        if(st.flags&SIM_VALID_ATR){
            put("ATR ");put_uint(st.atr_length);
            put(st.convention==1?" bytes direct, ":" bytes inverse, ");
            put_uint(st.voltage_mv);put(" mV\n");
        }
        if(st.flags&SIM_VALID_ICCID){put("ICCID ****");put(st.iccid_suffix);put("\n");}
        if(st.pin_state!=SIM_PIN_UNKNOWN){
            put("PIN ");
            put(st.pin_state==SIM_PIN_DISABLED?"disabled":st.pin_state==SIM_PIN_REQUIRED?"required":"blocked");
            put("\n");
        }
        if(st.flags&SIM_CLEANUP_FAILED)put("SIM power-down failed; stop probing\n");
        else if(st.flags&SIM_POWER_OFF)put("SIM power off confirmed\n");
        if(st.state==SIM_IO_ERROR||st.state==SIM_PROBING||st.state==SIM_BUSY)success=0;
        break;
    }
    case APP_bt: cmd_bt(argc, argv); break;
    case APP_battery: {
        if (argc > 2 || (*arg && !str_eq(arg, "status"))) { fail(-EINVAL_); break; }
        int fd = sys_open("/proc/battery", O_RDONLY);
        int rc = fd < 0 ? fd : stream_copy(fd);
        if (fd >= 0) sys_close(fd);
        if (rc < 0) fail(rc);
        break;
    }
    case APP_swapon: case APP_swapoff: cmd_swap(app, argc, argv); break;
    case APP_cat:
        if (argc == 2 && str_eq(arg, "/proc/kmsg")) {
            if (stream_output()) dmesg_stream(0);
            else display(sys_klog("", cbuf, sizeof cbuf));
            break;
        }
        if (argc <= 2 && (argc == 1 || str_eq(arg, "-") ||
            stream_output() || sys_ioctl(0, TIOCGPTY, 0) == 1)) {
            int fd = argc == 1 || str_eq(arg, "-") ? 0 : sys_open(arg, O_RDONLY);
            int rc = fd < 0 ? fd : stream_copy(fd);
            if (fd > 0) {
                int closed = sys_close(fd);
                if (rc >= 0 && closed < 0) rc = closed;
            }
            if (rc < 0) { sys_fslog(FSLOG_CAT,rc); fail(rc); }
            break;
        }
        cmd_cat(argc, argv); break;
    case APP_clear:
        put(sys_ioctl(1, TIOCGPTY, 0) == 1 ? "\033[2J\033[3J\033[H" : "\033[2J\033[H");
        break;
    case APP_cp: case APP_mv: cmd_copy(argc, argv, app == APP_mv); break;
    case APP_date: date_main(argc, argv); break;
    case APP_cpu:
        if (argc == 1) display(sys_cpu());
        else {
            unsigned page;
            if (argc != 2 || !parse_u32(arg, &page) || page == 0xffffffffu)
                fail(-EINVAL_);
            else display((int)svc3(SYS_CPU, (uint32_t)(uintptr_t)cbuf, sizeof cbuf, page + 1));
        }
        break;
    case APP_display: {
        static const char *const modes[DISP_MODES] = {
            "status", "pio", "pio-full", "lcdc", "dirty", "osd"
        };
        if (argc == 2 && str_eq(arg, "awake")) {
            int pid=svc3(SYS_LIGHT,LIGHT_IDLE_INHIBITOR_READ,0,0);
            if(pid<0)fail(pid);
            else if(pid){put("inhibitor pid ");put_uint((unsigned)pid);put("\n");}
            else put("inhibitor none\n");
            break;
        }
        if (argc == 2 && str_eq(arg, "stats")) {
            struct display_traffic t;
            int result = svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_TRAFFIC, (uintptr_t)&t, sizeof t);
            if (result < 0) { fail(result); break; }
            if (t.mode <= DISP_QUERY || t.mode >= DISP_MODES) { fail(-EIO_); break; }
            put(modes[t.mode]); put(" frames "); put_uint(t.frames);
            put("\npixels "); put_uint(t.pixels);
            put("\nOSD "); put_uint(t.osd_frames);
            put(" timeouts "); put_uint(t.timeouts); put("\n");
            break;
        }
        if (argc == 2 && str_eq(arg, "info")) {
            struct display_info i;
            int rc = svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_INFO, (uintptr_t)&i, sizeof i);
            if (rc < 0) { fail(rc); break; }
            if (i.version != DISPLAY_INFO_VERSION) { fail(-EIO_); break; }
            put("physical "); put_uint(i.physical_width); put("x"); put_uint(i.physical_height);
            put("\nlogical "); put_uint(i.logical_width); put("x"); put_uint(i.logical_height);
            put("\nrotation "); put_uint(i.rotation); put(" deg");
            put("\nformat "); put(i.format == DISPLAY_FORMAT_RGB565 ? "RGB565" : "unknown");
            put("\npanel refresh ");
            if (i.refresh_millihz && (i.flags & DISPLAY_INFO_REFRESH_VALID)) {
                unsigned hz = i.refresh_millihz / 1000, frac = i.refresh_millihz - hz * 1000;
                put_uint(hz); put("."); if (frac < 100) put("0"); if (frac < 10) put("0"); put_uint(frac); put(" Hz");
            } else put("unknown");
            put("\nvsync "); put(i.flags & DISPLAY_INFO_VSYNC ? "available" : "unverified");
            put("\nfps limit "); if (i.max_fps) put_uint(i.max_fps); else put("unlimited");
            put("\n");
            break;
        }
        if (argc >= 2 && str_eq(arg, "fps")) {
            unsigned limit = 0;
            if (argc > 3 || (argc == 3 && !str_eq(argv[2], "unlimited") &&
                (!*argv[2] || !parse_u32(argv[2], &limit) || limit > DISP_FPS_MAX))) {
                fail(-EINVAL_); break;
            }
            int rc = svc3(SYS_DISPLAY_MODE, argc == 3 ? DISP_FPS_SET : DISP_FPS_GET, limit, 0);
            if (rc < 0) fail(rc);
            else { if (rc) put_uint((unsigned)rc); else put("unlimited"); put("\n"); }
            break;
        }
        if (argc >= 2 && str_eq(arg, "rotation")) {
            unsigned degrees = 0;
            if (argc > 3 || (argc == 3 && (!parse_u32(argv[2], &degrees) || (degrees != 0 && degrees != 90 && degrees != 180 && degrees != 270)))) {
                fail(-EINVAL_); break;
            }
            if (argc == 3) {
                int rc = svc3(SYS_DISPLAY_MODE, DISP_ROTATION_SET, degrees, 0);
                if (rc < 0) fail(rc);
                else { put_uint((unsigned)rc); put(" deg requested\n"); }
            } else {
                struct display_info i;
                int rc = svc3(SYS_DISPLAY_STATS, DISPLAY_STATS_INFO, (uintptr_t)&i, sizeof i);
                if (rc < 0) fail(rc);
                else if (i.version != DISPLAY_INFO_VERSION) fail(-EIO_);
                else { put_uint(i.rotation); put(" deg\n"); }
            }
            break;
        }
        if (argc >= 2 && str_eq(arg, "mode")) {
            unsigned mode = DISP_QUERY;
            if (argc == 3 && !str_eq(argv[2], "default")) {
                mode = DISP_PIO;
                while (mode < DISP_MODES && !str_eq(argv[2], modes[mode])) mode++;
            }
            if (argc > 3 || mode >= DISP_MODES) { fail(-EINVAL_); break; }
            int rc = svc3(SYS_DISPLAY_MODE, argc == 3 ? DISP_MODE_SET_CONFIG : DISP_MODE_GET_CONFIG, mode, 0);
            if (rc < 0 || rc >= DISP_MODES) fail(rc < 0 ? rc : -EIO_);
            else { put(rc == DISP_QUERY ? "default" : modes[rc]); put("\n"); }
            break;
        }
        unsigned mode = DISP_QUERY;
        if (argc == 2)
            while (mode < DISP_MODES && !str_eq(arg, modes[mode])) mode++;
        if (argc > 2 || mode == DISP_MODES) { fail(-EINVAL_); break; }
        int rc = svc3(SYS_DISPLAY_MODE, mode, 0, 0);
        if (rc <= 0 || rc >= DISP_MODES) fail(rc < 0 ? rc : -EINVAL_);
        else { put(modes[rc]); put("\n"); }
        break;
    }
    case APP_df: case APP_lsblk:
        if (argc > 2 || (argc == 2 && (app == APP_lsblk || !str_eq(arg, "-h"))))
            fail(-EINVAL_);
        else {
            unsigned mode = app == APP_lsblk ? 2 : argc == 2;
            if (app == APP_df && stream_output()) mode |= DISKS_WAIT;
            int rc = svc3(SYS_DISKS, (uintptr_t)cbuf, sizeof cbuf, mode);
#ifdef PIOS_COREUTILS
            /* The package survives rollback to kernels without DISKS_WAIT. */
            if (rc == -EINVAL_ && (mode & DISKS_WAIT))
                rc = svc3(SYS_DISKS, (uintptr_t)cbuf, sizeof cbuf, mode & ~DISKS_WAIT);
#endif
            display(rc);
        }
        break;
    case APP_dmesg: case APP_logs:
#ifdef PIOS_NOR_BOOT
        if (argc == 2 && str_eq(arg, "--previous")) { dmesg_previous(); break; }
#endif
        if (argc == 2 && str_eq(arg, "--all")) dmesg_all();
        else if (argc == 3 && str_eq(arg, "-b") && text_len(argv[2]) <= 2) {
            copy_str(pbuf, "-b");
            copy_str(pbuf + 2, argv[2]);
            display(sys_klog(pbuf, cbuf, sizeof cbuf));
        } else if (argc <= 2 && stream_output() && !str_eq(arg, "-b")) {
            unsigned skip;
            if (!parse_u32(arg,&skip)) fail(-EINVAL_);
            else dmesg_stream(skip);
        } else if (argc <= 2) display(sys_klog(arg, cbuf, sizeof cbuf));
        else fail(-EINVAL_);
        break;
    case APP_echo:
        for (int i = 1; i < argc; i++) { if (i > 1) put(" "); put(argv[i]); }
        if (svc3(SYS_FDTYPE, 1, 0, 0) == FD_PIPE || sys_ioctl(0, TIOCGPTY, 0) == 1) put("\n");
        break;
    case APP_free: display(read_all("/proc/meminfo", cbuf, sizeof cbuf)); break;
    case APP_pkg: success = !pkg_cli(argc, argv, PIOS_PKG_VERSION); break;
    case APP_get: case APP_gsm: case APP_net: case APP_ping:
        if (app == APP_ping && sys_ioctl(1, TIOCGPTY, 0) == 1) {
            unsigned seq = 0;
            do {
                put("["); put_uint(++seq); put("] ");
                cmd_network(app, argc, argv);
                put("\n");
            } while (success && !svc3(SYS_SLEEP_MS, 1000, 0, 0));
        } else cmd_network(app, argc, argv);
        break;
    case APP_jobs: display(sys_job(cbuf, sizeof cbuf)); break;
    case APP_vibrate: {
        unsigned op=VIBRATE_STATUS, value=0;
        if (argc>2) { fail(-EINVAL_); break; }
        if (argc==2 && !str_eq(arg,"status")) {
            if (str_eq(arg,"off")) op=VIBRATE_STOP;
            else if (str_eq(arg,"enable")) { op=VIBRATE_ENABLE; value=1; }
            else if (str_eq(arg,"disable")) op=VIBRATE_ENABLE;
            else if (parse_u32(arg,&value) && value && value<=VIBRATE_MAX_MS)
                op=VIBRATE_PULSE;
            else { fail(-EINVAL_); break; }
        }
        int rc=svc3(SYS_VIBRATE,op,value,0);
        if (rc<0) fail(rc);
        else if (op==VIBRATE_STATUS) {
            put(rc&VIBRATE_ENABLED?"vibration enabled, ":"vibration disabled, ");
            put(rc&VIBRATE_ACTIVE?"active\n":"inactive\n");
        } else mutation_ok();
        break;
    }
    case APP_light:
        if (str_eq(arg, "keys")) cmd_keylight(argc, argv);
        else if (argc == 1 || (argc == 2 && str_eq(arg, "status"))) {
            int rc=svc3(SYS_LIGHT,LIGHT_DISPLAY_READ,0,0);
            if(rc<0)fail(rc);else{put_uint((unsigned)rc);put("%\n");}
        }
        else if (argc == 2) cmd_light(arg);
        else fail(-EINVAL_);
        break;
    case APP_ls: cmd_ls(argc, argv); break;
    case APP_mkdir: cmd_simple(FSLOG_MKDIR, 1, argc, arg); break;
    case APP_mount: cmd_mount(argc, arg, argc > 2 ? argv[2] : ""); break;
    case APP_procs:
        if (argc == 1 && stream_output()) process_table(0, 0);
        else if (argc == 1) display(sys_procs(cbuf, sizeof cbuf));
        else {
            unsigned page;
            if (argc != 2 || !parse_u32(arg, &page) || page == 0xffffffffu)
                fail(-EINVAL_);
            else display((int)svc3(SYS_PROCS, (uint32_t)(uintptr_t)cbuf, sizeof cbuf, page + 1));
        }
        break;
    case APP_ps:
        if (stream_output()) {
            process_table(0, 0);
        } else display(read_all("/proc/tasks", cbuf, sizeof cbuf));
        break;
    case APP_pwd: display(sys_getcwd(cbuf, sizeof cbuf)); break;
    case APP_rm: cmd_simple(FSLOG_RM, 2, argc, arg); break;
    case APP_rmdir: cmd_simple(FSLOG_RMDIR, 3, argc, arg); break;
    case APP_reboot: {
        int rc=argc==1 ? (int)svc3(SYS_BOOTCTL,BOOT_REBOOT,0,0) : -EINVAL_;
        if(rc) fail(rc); else put("rebooting");
        break;
    }
    case APP_bootctl: {
        struct boot_status s;
        if(argc>2){ fail(-EINVAL_); break; }
        if(argc==2 && str_eq(arg,"rollback")){
            int rc=svc3(SYS_BOOTCTL,BOOT_ROLLBACK,0,0);
            if(!rc) rc=boot_wait(&s);
            if(rc) fail(rc);
            break;
        }
        if(argc==2 && !str_eq(arg,"list") && !str_eq(arg,"status")){ fail(-EINVAL_); break; }
        int rc=boot_info(&s);
        if(rc){ fail(rc); break; }
        const char *states[]={"invalid","pending","tried","confirmed"};
        for(unsigned i=0;i<2;i++){
            put(i==s.running ? "* " : "  "); put(i ? "B " : "A ");
            unsigned id=s.version[i];
            put_uint(release_major(id)); put("."); put_uint(release_minor(id));
            put("."); put_uint(release_patch(id)); put(" "); put(states[s.state[i]]); put("\n");
        }
        if(!str_eq(arg,"list")){
            const char *names[]={"idle","check","erase","write","verify","rollback","pending reboot","retired","failed"};
            put(names[s.phase]);
            if(s.phase>=UPDATE_CHECK && s.phase<=UPDATE_ROLLBACK){
                put(" "); put_uint(s.percent); put("%");
            }
        }
        break;
    }
    case APP_shutdown: {
        int rc = sys_shutdown();
        if (rc < 0) fail(rc); else put("power off");
        break;
    }
    case APP_start: case APP_stop: {
        int rc = argc == 2 ? sys_task(app == APP_start ? TASK_OP_START : TASK_OP_STOP, arg) : -EINVAL_;
        if (rc < 0) fail(rc); else mutation_ok();
        break;
    }
    case APP_top:
        if (sys_ioctl(1, TIOCGPTY, 0) == 1 && argc == 1) {
            monitor();
        } else do_top();
        break;
    case APP_touch: cmd_simple(FSLOG_TOUCH, 0, argc, arg); break;
    case APP_tty: {
        int tty = sys_tty();
        unsigned vt = tty_vt_number(tty);
        if (vt) { put("tty"); put_uint(vt); }
        else if (tty >= TTY_FIRST_TAB) { put("pts"); put_uint((unsigned)tty - 1); }
        else put(tty == TTY_REMOTE ? "remote" : "-");
        break;
    }
    case APP_umount:
        if (argc == 2) cmd_umount(arg); else fail(-EINVAL_);
        break;
    case APP_uname: display(read_all("/proc/version", cbuf, sizeof cbuf)); break;
    case APP_uptime: display(read_all("/proc/uptime", cbuf, sizeof cbuf)); break;
    case APP_write: cmd_write(argc, argv); break;
    default: fail(-ENOENT_);
    }
}

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    if (argc > 0 && argv && argv[0]) {
        const char *name = basename(argv[0]);
#ifdef PIOS_COREUTILS
        if (str_eq(name, "coreutils")) {
            if (argc == 1 || cli_info("coreutils", argv[1], "coreutils COMMAND [ARG]", 1)) {
                if (argc == 1) put("coreutils COMMAND [ARG]\n");
                sys_exit(0);
            }
            --argc;
            name = *++argv;
        }
#define UTILITY(cmd) if (str_eq(name, #cmd)) { dispatch(APP_##cmd, argc, argv, envp); sys_exit(!success); }
#include "pios/coreutils.def"
#undef UTILITY
#else
        for (unsigned i = 0; i < APP_COUNT; ++i)
            if (str_eq(name, names[i])) {
#ifdef PIOS_NOR_BOOT
                if (i==APP_head || i==APP_tail) break;
#endif
                dispatch((enum applet)i, argc, argv, envp);
                sys_exit(!success);
            }
#endif
    }
    put_err(-ENOENT_);
    sys_exit(127);
}
