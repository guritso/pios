/* PiOS command lexer, foreground launcher, and directory state. */
#include "cli.h"

static char line[LINE_CAP];
static char path_env[PROC_PATH] = "/bin";
static char resolved[PROC_PATH];

static int split(char *s, char **argv)
{
    int argc = 0;
    for (;;) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        if (argc == PROC_ARGC) return -E2BIG_;
        if (*s == '"' || *s == '\'') {
            char quote = *s++;
            argv[argc++] = s;
            while (*s && *s != quote) s++;
            if (!*s || (s[1] && s[1] != ' ' && s[1] != '\t')) return -EINVAL_;
        } else {
            argv[argc++] = s;
            while (*s && *s != ' ' && *s != '\t') s++;
        }
        if (*s) *s++ = 0;
    }
    argv[argc] = 0;
    return argc;
}

static int prefix(const char *s, const char *p)
{
    while (*p) if (*s++ != *p++) return 0;
    return 1;
}

static int has_slash(const char *p)
{
    for (; *p; p++) if (*p == '/') return 1;
    return 0;
}

static int set_path(const char *path)
{
    if (text_len(path) >= PROC_PATH) return -ENAMETOOLONG_;
    const char *s = path;
    while (*s) {
        if (*s != '/') return -EINVAL_;
        do { s++; } while (*s && *s != ':');
        if (*s && !*++s) return -EINVAL_;
    }
    copy_str(path_env, path);
    return 0;
}

static int exec_name(int argc, char **argv, int legacy)
{
    const char *name = argv[0];
    if (!*name) return -EINVAL_;
    if (has_slash(name)) return sys_spawn(name, (unsigned)argc, argv);
    if (legacy) {
        /* Historically "run foo" tried CWD first, then /bin. */
        int rc = sys_spawn(name, (unsigned)argc, argv);
        if (rc != -ENOENT_) return rc;
    }
    const char *dir = legacy ? "/bin" : path_env;
    unsigned len = text_len(name);
    while (*dir) {
        unsigned n = 0;
        while (dir[n] && dir[n] != ':') n++;
        if (n + len + 2 <= sizeof resolved) {
            for (unsigned i = 0; i < n; i++) resolved[i] = dir[i];
            unsigned end = n;
            if (resolved[end - 1] != '/') resolved[end++] = '/';
            copy_str(resolved + end, name);
            int rc = sys_spawn(resolved, (unsigned)argc, argv);
            if (rc != -ENOENT_ && rc != -ENOTDIR_) return rc;
        }
        dir += n;
        if (*dir) dir++;
    }
    return -ENOENT_;
}

static void help(int argc, char **argv)
{
    unsigned offset = 0;
    if (argc > 2 || (argc == 2 && (!*argv[1] || !parse_u32(argv[1], &offset)))) {
        put_err(-EINVAL_);
        return;
    }
    int fd = sys_open("/bin", O_RDONLY | O_DIRECTORY);
    if (fd < 0) { put_err(fd); return; }
    char out[OUT_CAP] = "", name[PROC_NAME];
    unsigned used = 0, pos = 0;
    if (!offset) append_text(out, &used, sizeof out, "cd exit help run");
    int kind;
    while ((kind = sys_getdents(fd, name, sizeof name)) > 0) {
        if (kind != 1 || pos++ < offset) continue;
        if (used + text_len(name) + 20 >= sizeof out) {
            append_text(out, &used, sizeof out, "\n[offset ");
            append_uint(out, &used, sizeof out, pos - 1);
            append_char(out, &used, sizeof out, ']');
            break;
        }
        if (used) append_char(out, &used, sizeof out, ' ');
        append_text(out, &used, sizeof out, name);
    }
    sys_close(fd);
    if (kind < 0) put_err(kind);
    else put(out);
}

static void run_line(char *text)
{
    char *argv[PROC_ARGC + 1];
    int argc = split(text, argv);
    if (argc <= 0) { put_err(argc); return; }
    if (argc == 2) {
        static const struct { const char *name, *usage; } builtins[] = {
            {"cd", "cd DIR\nChange directory.\n\n  cd /sd"},
            {"exit", "exit\nEnd this shell."},
            {"help", "help [OFFSET]\nList commands.\n\n  cat --help"},
            {"run", "run APP [ARG ...]\nReport exit status.\n\n  run uname"},
        };
        for (unsigned i = 0; i < sizeof builtins / sizeof *builtins; ++i)
            if (str_eq(argv[0], builtins[i].name) &&
                cli_info(argv[0], argv[1], builtins[i].usage, 1)) return;
    }
    if (str_eq(argv[0], "exit") && argc == 1) sys_exit(0);
    if (str_eq(argv[0], "help")) {
        help(argc, argv);
        return;
    }
    if (str_eq(argv[0], "cd")) {
        int rc = argc == 2 && *argv[1] ? sys_chdir(argv[1]) : -EINVAL_;
        sys_fslog(FSLOG_CD, rc);
        if (rc) put_err(rc); else put("OK");
        return;
    }
    if (prefix(argv[0], "PATH=")) {
        int rc = argc == 1 ? set_path(argv[0] + 5) : -EINVAL_;
        if (rc) put_err(rc); else put("OK");
        return;
    }
    int legacy = str_eq(argv[0], "run");
    int pid = argc > legacy ? exec_name(argc - legacy, argv + legacy, legacy) : -EINVAL_;
    if (pid < 0) {
        if (!legacy && pid == -ENOENT_) {
            sys_fslog(FSLOG_UNKNOWN, pid);
            put("ENOENT: help");
        } else put_err(pid);
        return;
    }
    int status = 0, rc;
    do { rc = sys_wait(pid, &status); } while (rc == -EINTR_);
    if (rc < 0) put_err(rc);
    else if (legacy) {
        put("exit ");
        put_status(status);
    }
}

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    if (argc == 2 && cli_info("sh", argv[1], "sh\nRead commands from stdin.\nType help for commands.", 1))
        sys_exit(0);
    for (;;) {
        unsigned used = 0;
        for (;;) {
            char c = 0;
            int n = sys_read(0, &c, 1);
            if (!n) sys_exit(0); /* EOF on a pipe; consoles block instead. */
            if (n == 1) {
                if (c == '\n') break;
                if (c != '\r' && used + 1 < sizeof line) line[used++] = c;
            } else if (n != -EINTR_) sys_exit(1);
        }
        line[used] = 0;
        run_line(line);
    }
}
