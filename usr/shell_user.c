/* PiOS command lexer, foreground launcher, and directory state. */
#include "cli.h"
#include "env.h"
#include "pios/tty.h"

/* Independent of the old 112-byte command-message protocol. */
enum { SHELL_LINE_CAP = 512 };
static char line[SHELL_LINE_CAP], words[PROC_ARG_BYTES];
static unsigned exported;
static char *child_env[PROC_ENVC + 1];
static char resolved[PROC_PATH];
static int script_argc;
static char **script_argv;

static int identifier(char c, int first)
{
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (!first && c >= '0' && c <= '9');
}

struct redirect { uint16_t path; uint8_t fd, flags; };
/* The shortest valid redirect consumes two source bytes (>x). Reserve
 * one entry for the parser to reject a trailing operator without a path. */
static struct redirect redirects[SHELL_LINE_CAP / 2 + 1];
static unsigned nredirect, last_job;
static int background;
static int pipeline, stage_pid, command_status, previous_status, one_shot;
static unsigned source_depth;
enum { SOURCE_LEVELS = 4 };
struct source_buffer { char text[SHELL_LINE_CAP], bytes[128]; };
static struct source_buffer *source_buffers;

static void shell_error(int rc)
{
    if (rc < 0) command_status = 1;
    put_err(rc);
}

static int split(char *s, char **argv)
{
    char *out = words, *end = words + sizeof words;
    int argc = 0, target = 0;
    nredirect = background = 0;
    while (*s) {
        if (*s == ' ' || *s == '\t') { s++; continue; }
        if (*s == '&') {
            if (target || !argc) return -EINVAL_;
            s++;
            while (*s == ' ' || *s == '\t') s++;
            if (*s) return -EINVAL_;
            background = 1;
            break;
        }
        int explicit_fd = *s >= '0' && *s <= '2' && (s[1] == '>' || s[1] == '<');
        if (*s == '>' || *s == '<' || explicit_fd) {
            if (target) return -EINVAL_;
            struct redirect *r = &redirects[nredirect++];
            r->fd = explicit_fd ? *s++ - '0' : *s == '>';
            char op = *s++;
            if (op == '>' && *s == '&') {
                s++;
                if (*s < '0' || *s > '2') return -EINVAL_;
                r->flags = *s++ - '0';
                r->path = 0;
            } else {
                r->flags = op == '<' ? O_RDONLY : O_CREAT | O_WRONLY | O_TRUNC;
                if (op == '>' && *s == '>') {
                    s++;
                    r->flags = O_CREAT | O_WRONLY | O_APPEND;
                }
                target = 1;
            }
            continue;
        }
        if (target) {
            redirects[nredirect - 1].path = 1 + (unsigned)(out - words);
            target = 0;
        } else {
            if (argc == PROC_ARGC) return -E2BIG_;
            argv[argc++] = out;
        }
        char quote = 0;
        /* An unquoted tilde is a prefix only at the start of a word.
         * Do not expand quoted '~', ~user or embedded tildes. */
        if (*s == '~' && (!s[1] || s[1] == '/' || s[1] == ' ' || s[1] == '\t' ||
                          s[1] == '<' || s[1] == '>' || s[1] == '&')) {
            const char *home = getenv("HOME");
            if (home) {
                ++s;
                while (*home) {
                    if (out == end) return -E2BIG_;
                    *out++ = *home++;
                }
            }
        }
        while (*s && (quote || (*s != '&' && *s != '>' && *s != '<' && *s != ' ' && *s != '\t'))) {
            char c = *s++;
            if (c == quote) { quote = 0; continue; }
            if (!quote && (c == '"' || c == 39)) { quote = c; continue; }
            if (quote != 39 && c == '$' && (*s == '?' ||
                (*s == '{' && s[1] == '?' && s[2] == '}'))) {
                s += *s == '?' ? 1 : 3;
                char number[4] = "";
                unsigned count = 0;
                append_uint(number, &count, sizeof number, (unsigned)previous_status & 255u);
                if ((unsigned)(end - out) < count) return -E2BIG_;
                for (unsigned i = 0; i < count; ++i) *out++ = number[i];
            } else if (quote != 39 && c == '$' && ((*s >= '0' && *s <= '9') || *s == '#')) {
                char digit = *s++;
                const char *v = "";
                char number[12] = "";
                if (digit == '#') {
                    unsigned n = 0;
                    append_uint(number, &n, sizeof number, script_argc ? script_argc - 1 : 0);
                    v = number;
                } else if (digit - '0' < script_argc) v = script_argv[digit - '0'];
                while (*v) {
                    if (out == end) return -E2BIG_;
                    *out++ = *v++;
                }
            } else if (quote != 39 && c == '$' && (identifier(*s, 1) || *s == '{')) {
                int braces = *s == '{';
                s += braces;
                char *start = s;
                if (!identifier(*s, 1)) return -EINVAL_;
                while (identifier(*s, 0)) s++;
                if (braces && *s != '}') return -EINVAL_;
                char save = *s;
                *s = 0;
                char *v = getenv(start);
                *s = save;
                s += braces;
                if (v) while (*v) {
                    if (out == end) return -E2BIG_;
                    *out++ = *v++;
                }
            } else {
                if (out == end) return -E2BIG_;
                *out++ = c;
            }
        }
        if (quote) return -EINVAL_;
        if (out == end) return -E2BIG_;
        *out++ = 0;
    }
    if (target) return -EINVAL_;
    argv[argc] = 0;
    return argc;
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

    return 0;
}

/* The loader only accepts ELF. An ordinary text file may be interpreted
 * by the shell after a failed executable-format check. Verify the entire
 * file before dispatching commands; binary data is never a script. */
static int script_validate(int fd, int check_interpreter)
{
    if (svc3(SYS_FDTYPE, fd, 0, 0) != FD_FAT) return -EINVAL_;
    char first[128], buf[128];
    unsigned used = 0;
    unsigned utf8 = 0, low = 0x80, high = 0xbf;
    int first_line = 1, overflow = 0;
    for (;;) {
        int n = sys_read(fd, buf, sizeof buf);
        if (n < 0) return n;
        if (!n) break;
        for (int i = 0; i < n; ++i) {
            unsigned c = (unsigned char)buf[i];
            if ((c < 32 && c != '\t' && c != '\n' && c != '\r') || c == 127)
                return -EINVAL_;
            /* UTF-8 text is valid too; reject isolated continuations,
             * overlong encodings, surrogates and out-of-range scalars. */
            if (utf8) {
                if (c < low || c > high) return -EINVAL_;
                --utf8; low = 0x80; high = 0xbf;
            } else if (c >= 0x80) {
                if (c >= 0xc2 && c <= 0xdf) utf8 = 1;
                else if (c >= 0xe0 && c <= 0xef) {
                    utf8 = 2;
                    if (c == 0xe0) low = 0xa0;
                    if (c == 0xed) high = 0x9f;
                } else if (c >= 0xf0 && c <= 0xf4) {
                    utf8 = 3;
                    if (c == 0xf0) low = 0x90;
                    if (c == 0xf4) high = 0x8f;
                } else return -EINVAL_;
            }
            if (first_line) {
                if (c == '\n') first_line = 0;
                else if (used < sizeof first - 1) first[used++] = (char)c;
                else overflow = 1;
            }
        }
    }
    if (utf8) return -EINVAL_;
    if (check_interpreter && used >= 2 && first[0] == '#' && first[1] == '!') {
        if (overflow) return -EINVAL_;
        first[used] = 0;
        char *p = first + 2;
        while (*p == ' ' || *p == '\t') ++p;
        while (used && (first[used-1] == ' ' || first[used-1] == '\t' || first[used-1] == '\r'))
            first[--used] = 0;
        if (!str_eq(p, "/bin/sh")) return -EINVAL_;
    }
    return sys_lseek(fd, 0, SEEK_SET_);
}

static int exec_file(const char *name, int argc, char **argv, int restricted)
{
    if (restricted)
        return spawnve_flags(name, (unsigned)argc, argv, 0, SPAWN_RESTRICTED);
    int rc = spawnve(name, (unsigned)argc, argv, child_env);
    if (rc != -EINVAL_) return rc;
    int fd = sys_open(name, O_RDONLY | FD_CLOEXEC);
    if (fd < 0) return rc;
    int format = script_validate(fd, 1);
    sys_close(fd);
    if (format < 0) return format;
    if (argc > PROC_ARGC - 2) return -E2BIG_;
    char *args[PROC_ARGC + 1];
    args[0] = "sh";
    args[1] = "--";
    args[2] = (char *)name;
    for (int i = 1; i < argc; ++i) args[i+2] = argv[i];
    args[argc+2] = 0;
    return spawnve("/bin/sh", (unsigned)argc+2, args, child_env);
}

static int exec_name(int argc, char **argv, int legacy)
{
    unsigned count = 0;
    for (unsigned i = 0; environ[i]; i++)
        if (exported & (1u << i)) child_env[count++] = environ[i];
    child_env[count] = 0;
    int restricted = str_eq(argv[0], "restrict");
    if (restricted) {
        if (argc < 2) return -EINVAL_;
        ++argv;
        --argc;
    }
    const char *name = argv[0];
    if (!*name) return -EINVAL_;
    if (has_slash(name)) return exec_file(name, argc, argv, restricted);
    if (legacy) {
        /* Historically "run foo" tried CWD first, then /bin. */
        int rc = exec_file(name, argc, argv, restricted);
        if (rc != -ENOENT_) return rc;
    }
    const char *dir = legacy ? "/bin" : getenv("PATH");
    if (!dir) return -ENOENT_;
    unsigned len = text_len(name);
    while (*dir) {
        unsigned n = 0;
        while (dir[n] && dir[n] != ':') n++;
        if (n && n + len + 2 <= sizeof resolved) {
            for (unsigned i = 0; i < n; i++) resolved[i] = dir[i];
            unsigned end = n;
            if (resolved[end - 1] != '/') resolved[end++] = '/';
            copy_str(resolved + end, name);
            int rc = exec_file(resolved, argc, argv, restricted);
            if (rc != -ENOENT_ && rc != -ENOTDIR_) return rc;
        }
        dir += n;
        if (*dir) dir++;
    }
    return -ENOENT_;
}

/* Keep the help listing's workspace off the recursive source/dispatch stack. */
static __attribute__((noinline)) void help(int argc, char **argv)
{
    unsigned offset = 0;
    if (argc > 2 || (argc == 2 && (!*argv[1] || !parse_u32(argv[1], &offset)))) {
        shell_error(-EINVAL_);
        return;
    }
    int fd = sys_open("/bin", O_RDONLY | O_DIRECTORY);
    if (fd < 0) { shell_error(fd); return; }
    /* A real VT, PTY or redirected stream must not inherit the old
       one-message command-list limit. Legacy framed offsets remain. */
    int type = svc3(SYS_FDTYPE,1,0,0);
    if (tty_vt_number(sys_tty()) || sys_ioctl(1,TIOCGPTY,0)==1 ||
        type==FD_PIPE || type==FD_FAT || one_shot) {
        char name[PROC_NAME];
        unsigned pos=0;
        int kind,used=0;
        if (!offset) { put("cd exit help run restrict export unset . fg bg wait kill disown"); used=1; }
        while ((kind=sys_getdents(fd,name,sizeof name))>0) {
            if(kind!=1||pos++<offset)continue;
            if(used)put(" ");
            put(name);used=1;
        }
        int closed=sys_close(fd);
        if(kind<0||closed<0)shell_error(kind<0?kind:closed);
        else if(used)put("\n");
        return;
    }
    char out[OUT_CAP] = "", name[PROC_NAME];
    unsigned used = 0, pos = 0;
    if (!offset) append_text(out, &used, sizeof out, "cd exit help run restrict export unset . fg bg wait kill disown");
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
    if (kind < 0) shell_error(kind);
    else put(out);
}

static int assign(char *word, int publish, int remove)
{
    char *eq = word;
    if (!identifier(*eq, 1)) return -EINVAL_;
    while (identifier(*eq, 0)) eq++;
    if (*eq && (*eq != '=' || remove)) return -EINVAL_;
    char *value = *eq ? eq + 1 : 0;
    *eq = 0;
    if (value && str_eq(word, "PATH")) {
        int rc = set_path(value);
        if (rc) return rc;
    }
    char *old = getenv(word);
    unsigned mask = exported;
    if (old) {
        for (unsigned i = 0; environ[i]; i++) {
            if (environ[i] != old - text_len(word) - 1) continue;
            unsigned bit = 1u << i;
            if (mask & bit) publish = 1;
            mask = (mask & (bit - 1)) | ((mask >> 1) & ~(bit - 1));
            break;
        }
    }
    int rc = remove ? unsetenv(word) : setenv(word, value ? value : old ? old : "", 1);
    if (!rc) {
        exported = mask;
        if (publish && !remove) exported |= 1u << (process_env.count - 1);
    }
    return rc;
}

static void wait_child(int pid, unsigned id, int legacy)
{
    int status = 0, rc;
    do { rc = sys_wait(pid, &status); } while (rc == -EINTR_);
    command_status = status < 0 ? 128 - status : status;
    if (rc < 0) shell_error(rc);
    else if (status == -SIGTSTP) {
        if (!id) id = ++last_job;
        svc3(SYS_JOBCTL, JOB_TRACK, pid, id);
        put("["); put_uint(id); put("] Stopped");
    } else if (legacy) {
        put("exit ");
        put_status(status);
    }
}

static int jobs(int argc, char **argv)
{
    const char *name = argv[0];
    int list = str_eq(name, "jobs"), fg = str_eq(name, "fg"), bg = str_eq(name, "bg");
    int disown = str_eq(name, "disown");
    int kill = str_eq(name, "kill"), wait = str_eq(name, "wait");
    if (!(disown || list || fg || bg || kill || wait)) return 0;
    if (argc == 2 && cli_info(name, argv[1],
        "jobs | fg %N | bg %N\nkill PID | wait [PID|%N]\ndisown %N", 1)) return 1;
    unsigned target = 0, cursor = 0;
    int by_id = argc > 1 && argv[1][0] == '%';
    if (argc > 2 || (list && argc > 1) || (kill && argc == 1) ||
        (argc == 2 && (!parse_u32(argv[1] + by_id, &target) || !target))) {
        shell_error(-EINVAL_); return 1;
    }
    if (kill && !by_id) {
        shell_error(svc3(SYS_KILL, target, SIGTERM, 0));
        return 1;
    }
    struct job_info j, selected = {0};
    while (svc3(SYS_JOBCTL, JOB_QUERY, cursor, (uintptr_t)&j) == 1) {
        cursor = j.id;
        if (list) {
            if (selected.id) put("\n");
            put("["); put_uint(j.id); put("] "); put_uint(j.pid);
            put(j.state == PROC_STOPPED ? " Stopped " : j.state == PROC_ZOMBIE ? " Done " : " Running ");
            put(j.name);
            if (j.state == PROC_ZOMBIE) wait_child(j.pid, j.id, 0);
        } else if (target && target != (by_id ? j.id : (unsigned)j.pid)) continue;
        selected = j;
        if (wait) {
            int status, rc = sys_wait(j.pid, &status);
            if (rc < 0) { shell_error(rc); return 1; }
            if (target) command_status = status < 0 ? 128 - status : status;
        }
    }
    if (list) return !!cursor; /* keep the file-copy applet available */
    if (!selected.id) {
        if (!wait || target) shell_error(-ECHILD_);
    } else if (disown) shell_error(svc3(SYS_JOBCTL, JOB_DISOWN, selected.pid, 0));
    else if (kill) shell_error(svc3(SYS_JOBCTL, JOB_SIGNAL, selected.pid, SIGTERM));
    else if (!wait) {
        int rc = svc3(SYS_JOBCTL, fg ? JOB_FG : JOB_BG, selected.pid, 0);
        if (rc < 0) shell_error(rc);
        else if (fg) wait_child(selected.pid, selected.id, 0);
    }
    return 1;
}

static void exec_error(const char *name, int rc, int legacy)
{
    if (!legacy && rc == -ENOENT_) {
        sys_fslog(FSLOG_UNKNOWN, rc);
        command_status = 127;
        if (!tty_vt_number(sys_tty()) && !one_shot &&
            svc3(SYS_FDTYPE, 0, 0, 0) == FD_CONSOLE && sys_ioctl(0, TIOCGPTY, 0) == 0)
            err_text("ENOENT: help"); /* Legacy framed reply. */
        else {
            err_text(name);
            err_text(": command not found");
        }
    } else {
        shell_error(rc);
        if (!legacy && (rc == -EACCES_ || rc == -EISDIR_)) command_status = 126;
    }
}

static void source_builtin(int argc, char **argv);

static void dispatch(int argc, char **argv)
{
    if (pipeline) {
        stage_pid = exec_name(argc, argv, 0);
        if (stage_pid < 0) exec_error(argv[0], stage_pid, 0);
        return;
    }
    if (jobs(argc, argv)) return;
    if (argc == 2) {
        static const struct { const char *name, *usage; } builtins[] = {
            {"export", "export NAME[=VALUE]\nPass a variable to apps."},
            {"unset", "unset NAME\nRemove a variable."},
            {"cd", "cd [DIR]\nChange to DIR or HOME.\n\n  cd /sd"},
            {"exit", "exit\nEnd this shell."},
            {"help", "help [OFFSET]\nList commands.\n\n  cat --help"},
            {"run", "run APP [ARG ...]\nReport exit status.\n\n  run uname"},
            {".", ". FILE\nRead commands into the current shell."},
        };
        for (unsigned i = 0; i < sizeof builtins / sizeof *builtins; ++i)
            if (str_eq(argv[0], builtins[i].name) &&
                cli_info(argv[0], argv[1], builtins[i].usage, 1)) return;
    }
    if (str_eq(argv[0], "export") || str_eq(argv[0], "unset")) {
        int rc = argc == 2 ? assign(argv[1], 1, str_eq(argv[0], "unset")) : -EINVAL_;
        if (rc) shell_error(rc);
        return;
    }
    if (str_eq(argv[0], ".")) {
        source_builtin(argc, argv);
        return;
    }
    if (str_eq(argv[0], "exit")) {
        unsigned code = (unsigned)previous_status;
        if (argc > 2 || (argc == 2 && !parse_u32(argv[1], &code))) {
            shell_error(-EINVAL_);
            return;
        }
        sys_exit(code & 255);
    }
    if (str_eq(argv[0], "help")) {
        help(argc, argv);
        return;
    }
    if (str_eq(argv[0], "cd")) {
        const char *dest = argc == 1 ? getenv("HOME") : argc == 2 ? argv[1] : 0;
        if (argc == 1 && !dest) {
            sys_fslog(FSLOG_CD, -EINVAL_);
            command_status = 1;
            err_text("cd: HOME not set");
            return;
        }
        int rc = dest && *dest ? sys_chdir(dest) : -EINVAL_;
        sys_fslog(FSLOG_CD, rc);
        if (rc) shell_error(rc);
        else if (!one_shot && !tty_vt_number(sys_tty()) &&
                 svc3(SYS_FDTYPE, 1, 0, 0) == FD_CONSOLE && sys_ioctl(0, TIOCGPTY, 0) == 0)
            put("OK"); /* Legacy command/reply client, never a terminal byte stream. */
        return;
    }
    int legacy = str_eq(argv[0], "run");
    if (background) {
        int rc = svc3(SYS_JOBCTL, JOB_PREPARE, last_job + 1, 0);
        if (rc < 0) { shell_error(rc); return; }
    }
    int pid = argc > legacy ? exec_name(argc - legacy, argv + legacy, legacy) : -EINVAL_;
    if (pid < 0) {
        if (background) svc3(SYS_JOBCTL, JOB_PREPARE, 0, 0);
        exec_error(argv[0], pid, legacy);
        return;
    }
    if (background) {
        background = pid;
        last_job++;
        return;
    }
    wait_child(pid, 0, legacy);
}

static void execute(int argc, char **argv)
{
    int n = 0;
    while (n < argc && identifier(argv[n][0], 1)) {
        char *s = argv[n];
        while (identifier(*s, 0)) s++;
        if (*s != '=') break;
        n++;
    }
    if (!n) { dispatch(argc, argv); return; }
    struct environment saved;
    unsigned flags = exported;
    unsigned char *a = (unsigned char *)&saved, *b = (unsigned char *)&process_env;
    for (unsigned i = 0; i < sizeof saved; i++) a[i] = b[i];
    int rc = 0;
    for (int i = 0; !rc && i < n; i++) rc = assign(argv[i], n < argc, 0);
    if (!rc && n == argc) {
        if (!source_depth && !one_shot && !tty_vt_number(sys_tty()) &&
            svc3(SYS_FDTYPE, 1, 0, 0) == FD_CONSOLE && sys_ioctl(0, TIOCGPTY, 0) == 0)
            put("OK"); /* Legacy command/reply protocol. */
        return;
    }
    if (rc) shell_error(rc);
    else dispatch(argc - n, argv + n);
    for (unsigned i = 0; i < sizeof saved; i++) b[i] = a[i];
    exported = flags;
    env_index();
}

static int duplicate(int src, int dst)
{
    return svc3(SYS_DUP, src, dst, 0);
}

static void stage(char *text, int in, int out)
{
    char *argv[PROC_ARGC + 1];
    int argc = split(text, argv);
    if (argc < 0) { shell_error(argc); return; }
    int saved[3] = {-1, -1, -1};
    int rc = 0;
    if (pipeline && (!argc || background)) { shell_error(-EINVAL_); return; }
    for (int i = 0; i < 2; i++) {
        int fd = i ? out : in;
        if (fd < 0) continue;
        saved[i] = duplicate(i, -1);
        rc = saved[i] < 0 ? saved[i] : duplicate(fd, i);
        if (rc < 0) break;
    }
    for (unsigned i = 0; rc >= 0 && i < nredirect; i++) {
        struct redirect *r = &redirects[i];
        int *old = &saved[r->fd];
        if (*old < 0 && (*old = duplicate(r->fd, -1)) < 0) { rc = *old; break; }
        int fd = r->path ? sys_open(words + r->path - 1, r->flags) : r->flags;
        if (fd < 0) { rc = fd; break; }
        rc = duplicate(fd, r->fd);
        if (r->path) sys_close(fd);
        if (rc < 0) break;
    }
    if (rc < 0) shell_error(rc);
    else if (argc) execute(argc, argv);
    for (int i = 0; i < 3; i++) if (saved[i] >= 0) {
        duplicate(saved[i], i);
        sys_close(saved[i]);
    }
    if (background > 1) {
        put("["); put_uint(last_job); put("] "); put_uint(background);
    }
}

static void run_line(char *text)
{
    while (*text == ' ' || *text == '\t') ++text;
    if (!*text || *text == '#') return;
    previous_status = command_status;
    command_status = 0; /* Builtins without output succeed, too. */
    char *parts[MAX_PIPES + 1] = {text};
    unsigned stages = 1;
    char quote = 0;
    int bg = 0;
    for (char *s = text; *s; s++) {
        if (quote) { if (*s == quote) quote = 0; continue; }
        if (*s == 39 || *s == '"') { quote = *s; continue; }
        if (*s == '|') {
            if (stages == MAX_PIPES + 1) { shell_error(-E2BIG_); return; }
            *s = 0;
            parts[stages++] = s + 1;
        } else if (*s == '&' && stages > 1 && s[-1] != '>') {
            *s++ = 0;
            while (*s == ' ' || *s == '\t') s++;
            if (*s) { shell_error(-EINVAL_); return; }
            bg = 1;
            break;
        }
    }
    if (quote) { shell_error(-EINVAL_); return; }
    if (stages == 1) { stage(text, -1, -1); return; }
    int leader = 0, prev = -1;
    pipeline = 1;
    for (unsigned i = 0; i < stages; i++) {
        int fds[2] = {-1,-1};
        int rc = i + 1 == stages ? 0 : svc3(SYS_PIPE2, (uintptr_t)fds, 0, 0);
        if (!rc && leader) rc = svc3(SYS_JOBCTL, JOB_JOIN, leader, 0);
        if (!rc && !leader && bg) rc = svc3(SYS_JOBCTL, JOB_PREPARE, last_job + 1, 0);
        stage_pid = 0;
        if (rc < 0) shell_error(rc);
        else stage(parts[i], prev, fds[1]);
        if (prev >= 0) sys_close(prev);
        if (fds[1] >= 0) sys_close(fds[1]);
        prev = fds[0];
        if (stage_pid <= 0) {
            if (prev >= 0) sys_close(prev);
            svc3(SYS_JOBCTL, JOB_JOIN, 0, 0);
            svc3(SYS_JOBCTL, JOB_PREPARE, 0, 0);
            if (leader) {
                svc3(SYS_JOBCTL, JOB_SIGNAL, leader, SIGKILL);
                sys_wait(leader, 0);
            }
            pipeline = 0;
            return;
        }
        if (!leader) leader = stage_pid;
    }
    pipeline = 0;
    if (!bg) wait_child(leader, 0, 0);
    else {
        put("["); put_uint(++last_job); put("] "); put_uint(leader);
    }
}

static void command_too_long(void)
{
    command_status = 2;
    err_text("E2BIG: command too long; not executed\n");
}

/* Source regular, newline-delimited shell commands on the same shell stack.
 * This uses the actual parser/dispatcher; it is not an independent config
 * grammar. The shell's existing syntax limitations still apply. */
static int source_open(const char *name, int search)
{
    if (!*name) return -EINVAL_;
    if (!search || has_slash(name)) return sys_open(name, O_RDONLY | FD_CLOEXEC);
    const char *path = getenv("PATH");
    if (!path) return -ENOENT_;
    char file[PROC_PATH];
    unsigned len = text_len(name);
    while (*path) {
        unsigned n = 0;
        while (path[n] && path[n] != ':') ++n;
        if (n && n + len + 2 <= sizeof file) {
            for (unsigned i = 0; i < n; ++i) file[i] = path[i];
            unsigned end = n;
            if (file[end - 1] != '/') file[end++] = '/';
            copy_str(file + end, name);
            int fd = sys_open(file, O_RDONLY | FD_CLOEXEC);
            if (fd != -ENOENT_ && fd != -ENOTDIR_) return fd;
        }
        path += n;
        if (*path) ++path;
    }
    return -ENOENT_;
}

static char *source_strip_comment(char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    char quote = 0;
    int boundary = 1;
    for (char *p = s; *p; ++p) {
        if (quote) {
            if (*p == quote) quote = 0;
            boundary = 0;
        } else if (*p == '#' && boundary) {
            *p = 0;
            break;
        } else if (*p == '"' || *p == 39) {
            quote = *p;
            boundary = 0;
        } else boundary = *p == ' ' || *p == '\t';
    }
    return s;
}

static int source_line(char *text)
{
    char *cmd = source_strip_comment(text);
    if (!*cmd) return 0;
    run_line(cmd);
    if (sys_ioctl(1, TIOCGOPENLINE, 0) == 1) put("\n");
    return 1;
}

static void source_path_mode(const char *name, int search, int optional, int script)
{
    /* Nested scripts retain parser call frames on the small process stack.
     * Allocate shared scratch space only when sourcing an actual file and
     * keep per-level input away from that stack. */
    if (source_depth >= SOURCE_LEVELS) { shell_error(-E2BIG_); return; }
    int fd = source_open(name, search);
    if (fd < 0) {
        if (!optional || (fd != -ENOENT_ && fd != -ENOTDIR_ && fd != -ENODEV_ && fd != -ENOTFAT_))
            shell_error(fd);
        return;
    }
    if (svc3(SYS_FDTYPE, fd, 0, 0) != FD_FAT) {
        sys_close(fd);
        shell_error(-EINVAL_);
        return;
    }
    if (script) {
        int rc = script_validate(fd, 0);
        if (rc < 0) { sys_close(fd); shell_error(rc); return; }
    }
    if (!source_buffers) {
        int page = svc3(SYS_ALLOC_PAGE, 0, 0, 0);
        if (page < 0) { sys_close(fd); shell_error(page); return; }
        source_buffers = (struct source_buffer *)(uintptr_t)page;
    }
    struct source_buffer *frame = source_buffers + source_depth;
    char *text = frame->text, *buf = frame->bytes;
    unsigned used = 0;
    int old_bg = background, old_stage = stage_pid;
    ++source_depth;
    int ran = 0;
    command_status = optional ? 0 : previous_status;
    for (;;) {
        int n = sys_read(fd, buf, sizeof frame->bytes);
        if (n < 0) { shell_error(n); break; }
        if (!n) {
            if (used) { text[used] = 0; ran |= source_line(text); }
            if (!ran) command_status = 0;
            break;
        }
        for (int i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\r') continue;
            if (c == '\n') {
                text[used] = 0;
                ran |= source_line(text);
                used = 0;
            } else if (!c || used == sizeof frame->text - 1) {
                shell_error(!c ? -EINVAL_ : -E2BIG_);
                goto done;
            } else text[used++] = c;
        }
    }
done:
    sys_close(fd);
    --source_depth;
    background = old_bg;
    stage_pid = old_stage;
}

static void source_path(const char *name, int search, int optional)
{
    source_path_mode(name, search, optional, 0);
}

static void source_builtin(int argc, char **argv)
{
    if (argc != 2 || background) { shell_error(-EINVAL_); return; }
    source_path(argv[1], 1, 0);
}

/* ENV is parameter-expanded before it is used as a file name. This is
 * deliberately not command substitution or a second eval pass. */
static int expand_startup_path(const char *s, char *path)
{
    unsigned n = 0;
    while (*s) {
        if (*s != '$') {
            if (n + 1 >= PROC_PATH) return -ENAMETOOLONG_;
            path[n++] = *s++;
            continue;
        }
        ++s;
        int braces = *s == '{';
        s += braces;
        if (!identifier(*s, 1)) return -EINVAL_;
        char key[PROC_PATH];
        unsigned k = 0;
        while (identifier(*s, 0)) {
            if (k + 1 >= sizeof key) return -ENAMETOOLONG_;
            key[k++] = *s++;
        }
        key[k] = 0;
        if (braces && *s++ != '}') return -EINVAL_;
        const char *v = getenv(key);
        if (v) while (*v) {
            if (n + 1 >= PROC_PATH) return -ENAMETOOLONG_;
            path[n++] = *v++;
        }
    }
    path[n] = 0;
    return 0;
}

static void shell_startup(int login)
{
    char path[PROC_PATH];
    if (login) {
        if (!getenv("PROMPT_STATUS_COLOR")) {
            char default_color[] = "PROMPT_STATUS_COLOR=1";
            (void)assign(default_color, 1, 0);
        }
        source_path("/etc/profile", 0, 1);
        const char *home = getenv("HOME");
        if (home && *home) {
            unsigned n = text_len(home);
            if (n + sizeof "/.profile" <= sizeof path) {
                copy_str(path, home);
                copy_str(path + n, "/.profile");
                source_path(path, 0, 1);
            } else shell_error(-ENAMETOOLONG_);
        }
    }
    const char *env = getenv("ENV");
    if (env && *env) {
        int rc = expand_startup_path(env, path);
        if (rc < 0) shell_error(rc);
        else if (*path) source_path(path, 0, 1);
    }
    command_status = 0;
}

/* Optional local seat target, not a shell script. Read and validate the
 * complete file before spawning exactly one foreground executable. The
 * regular login shell remains its parent and supports normal job control. */
static void local_session_start(void)
{
    int fd = sys_open("/etc/pios/session.conf", O_RDONLY | FD_CLOEXEC);
    int rc = fd;
    if (fd < 0) {
        if (fd == -ENOENT_ || fd == -ENOTDIR_ || fd == -ENODEV_ || fd == -ENOTFAT_)
            return; /* Default: a text console. */
        goto error;
    }
    rc = -EINVAL_;
    unsigned used = 0;
    if (svc3(SYS_FDTYPE, fd, 0, 0) != FD_FAT) goto close_error;
    for (;;) {
        if (used == sizeof line - 1) {
            char extra;
            rc = sys_read(fd, &extra, 1);
            if (rc > 0) rc = -E2BIG_;
            break;
        }
        rc = sys_read(fd, line + used, sizeof line - 1 - used);
        if (rc <= 0) break;
        used += (unsigned)rc;
    }
    sys_close(fd);
    if (rc < 0) goto error;
    rc = -EINVAL_;
    for (unsigned i = 0; i < used; ++i) {
        unsigned c = (unsigned char)line[i];
        if ((c < 32 && c != '\n' && c != '\r' && c != '\t') || c > 126)
            goto error;
    }
    line[used] = 0;
    char *command = 0, *p = line;
    while (*p) {
        char *end = p;
        while (*end && *end != '\n') ++end;
        int last = !*end;
        *end = 0;
        if (end > p && end[-1] == '\r') end[-1] = 0;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p && *p != '#') {
            if (command) goto error; /* Never execute multiple commands. */
            command = p;
        }
        if (last) break;
        p = end + 1;
    }
    if (!command) return;
    char *argv[PROC_ARGC + 1];
    unsigned argc = 0;
    p = command;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p || *p == '#') break;
        if (argc == PROC_ARGC) { rc = -E2BIG_; goto error; }
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t') {
            /* Only literal words, no expansion or shell syntax. */
            char c = *p++;
            if (c == '\r' || c == '|' || c == '&' || c == '>' || c == '<' ||
                c == ';' || c == '$' || c == '`' || c == '\\' || c == '"' || c == 39)
                goto error;
        }
        if (*p) *p++ = 0;
    }
    if (!argc || argv[0][0] != '/') goto error;
    argv[argc] = 0;
    rc = sys_ioctl(0, TIOCWAITSTORAGE, 0);
    if (rc < 0) goto error;
    rc = exec_name((int)argc, argv, 0);
    if (rc < 0) goto error;
    wait_child(rc, 0, 0);
    if (command_status && command_status != 128 + SIGTSTP) {
        put("session: exit "); put_uint((unsigned)command_status); put("\n");
    }
    return;
close_error:
    sys_close(fd);
error:
    err_text("session.conf: "); shell_error(rc); err_text("\n");
}

#include "line_edit.h"

/* Display MOTD only for an interactive login (argv[0] == "-sh").
 * Do not add bytes to an SSH exec, non-PTY command stream, or subshell. */
static int motd_line(const char *path,char *buf)
{
    int fd=sys_open(path,O_RDONLY);
    if(fd<0)return 0;
    int n=sys_read(fd,buf,127);
    sys_close(fd);
    if(n<=0)return 0;
    buf[n]=0;
    for(int i=0;i<n;i++)if(buf[i]=='\n'){buf[i]=0;break;}
    return 1;
}

static void system_greeting(char *buf)
{
    if(motd_line("/proc/version",buf)){
        put("Welcome to "); put(buf); put("\n\n");
    }
    if(motd_line("/proc/uptime",buf)){
        unsigned ms=0;
        for(char *s=buf;*s>='0'&&*s<='9';s++)ms=10*ms+*s-'0';
        extern unsigned __aeabi_uidiv(unsigned,unsigned);
        unsigned sec=ms/1000, min=__aeabi_uidiv(sec,60), hour=__aeabi_uidiv(min,60);
        put("  Uptime     "); put_uint(hour); put("h ");
        put_uint(min-hour*60); put("m "); put_uint(sec-min*60); put("s\n");
    }
    if(!svc3(SYS_RAM,(uintptr_t)buf,128,0)){
        char *total=buf+4,*used=total;
        while(*used && *used!=' ')used++;
        if(*used){
            *used++=0;
            char *end=used;while(*end && *end!=' ')end++;
            *end=0;
            put("  Memory     ");put(used);put(" / ");put(total);put(" KiB\n");
        }
    }
    if(motd_line("/proc/net",buf)){put("  Network    ");put(buf);put("\n");}
    put("\n");
}

static void login_motd(void)
{
    char buf[128];
    int fd = sys_open("/etc/motd", O_RDONLY);
    if (fd < 0) {
        if(fd==-ENOENT_) system_greeting(buf);
        return;
    }
    int n, last = '\n', first=1;
    while ((n = sys_read(fd, buf, sizeof buf)) > 0) {
        if(first){char info[128];system_greeting(info);first=0;}
        int pos = 0;
        while (pos < n) {
            int written = sys_write(1, buf + pos, n - pos);
            if (written <= 0) {
                sys_close(fd);
                return;
            }
            pos += written;
        }
        last = buf[n - 1];
    }
    sys_close(fd);
    if (last != '\n') put("\n");
}

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    env_init(envp);
    exported = (1u << process_env.count) - 1;
    script_argc = argc ? 1 : 0;
    script_argv = argv;
    if (argc == 3 && str_eq(argv[1], "-c")) {
        one_shot = 1;
        run_line(argv[2]);
        sys_exit(command_status & 255);
    }
    if (argc == 2 && cli_info("sh", argv[1], "sh [-c COMMAND] [SCRIPT [ARG ...]]\nRead commands from stdin or a script.\nType help for commands.", 1))
        sys_exit(0);
    if (argc > 1) {
        int first = str_eq(argv[1], "--") ? 2 : 1;
        if (first == argc || (first == 1 && argv[1][0] == '-')) {
            shell_error(-EINVAL_);
            sys_exit(2);
        }
        one_shot = 1;
        script_argc = argc - first;
        script_argv = argv + first;
        source_path_mode(script_argv[0], 0, 0, 1);
        sys_exit(command_status & 255);
    }
    int login = argc == 1 && str_eq(argv[0], "-sh");
    int startup_done = 0;
    for (;;) {
        int interactive = sys_ioctl(0, TIOCGPTY, 0) == 1;
        int local = tty_vt_number(sys_tty()) &&
                    svc3(SYS_FDTYPE, 0, 0, 0) == FD_CONSOLE;
        if (!startup_done && (interactive || local)) {
            if (login && interactive && getenv("PIOS_REMOTE")) login_motd();
            shell_startup(login);
            if(local && login) {
                const char *binding=getenv("PIOS_FN0");
                struct local_bind b={'0',binding ? binding : "/bin/screenshot"};
                int rc=sys_ioctl(0,TIOCSLOCALBIND,&b);
                if(rc<0 && rc!=-ENOTTY_) shell_error(rc);
            }
            startup_done = 1;
            if (local && login && sys_tty() == TTY_LOCAL)
                local_session_start();
            if (interactive || (local && login)) history_load(!interactive);
        }
        if (interactive) {
            int n = edit_command();
            if (n < 0) sys_exit(0);
            if (n) {
                run_line(line);
                if (sys_ioctl(1, TIOCGOPENLINE, 0) == 1) put("\n");
            }
            continue;
        }
        if (local) {
            struct local_prompt prompt;
            get_prompt(&prompt);
            sys_ioctl(0, TIOCSETLOCALPROMPT, &prompt);
        }
        unsigned used = 0;
        int interrupted = 0, overflow = 0, eof = 0;
        for (;;) {
            char c = 0;
            int n = svc3(SYS_READCMD, 0, (uintptr_t)&c, 1);
            if (!n) { eof = 1; break; } /* Pipe EOF; consoles block. */
            if (n == 1) {
                if (c == '\n') break;
                if (c == '\r') continue;
                if (used + 1 == sizeof line || !c) overflow = 1;
                if (!overflow) line[used++] = c;
            } else if (n == -EINTR_) { interrupted = 1; break; }
            else sys_exit(1);
        }
        if (interrupted) { command_status = 130; continue; }
        if (overflow) command_too_long();
        else if (used) {
            line[used] = 0;
            if (local && login && !eof) history_save(used);
            run_line(line);
        }
        if (eof) sys_exit((unsigned)command_status & 255);
    }
}
