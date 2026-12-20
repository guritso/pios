/* Shared CLI for the resident bootstrap and installable pkg executable. */
#pragma once
#include "user.h"

static int pkg_queued(const char *s)
{
    const char *prefix = "queued ";
    while (*prefix) if (*s++ != *prefix++) return 0;
    return text_len(s) == 8;
}

static int pkg_help(const char *s)
{
    return str_eq(s, "-h") || str_eq(s, "--help");
}

/* The legacy one-reply console has its own progress protocol. A PTY,
 * physical terminal or redirected stream can receive incremental output. */
static int pkg_logs(void)
{
    struct termios attr;
    return !svc3(SYS_ISATTY, 1, 0, 0) || tcgetattr(1, &attr) == 0;
}

static int pkg_transfer(unsigned op, const char *name, int upgrade, char *reply)
{
    int rc = sys_net(op, name, reply, OUT_CAP);
    if (rc == -EEXIST_ && upgrade) {
        op = NET_OP_PKG_UPDATE;
        rc = sys_net(op, name, reply, OUT_CAP);
    }
    if (rc || (op == NET_OP_PKG_LIST && !pkg_queued(reply))) return rc;
    if (!pkg_queued(reply)) return -EIO_;
    char id[9];
    copy_str(id, reply + sizeof "queued " - 1);
    if (op != NET_OP_PKG_LIST && pkg_logs()) {
        put(op == NET_OP_PKG_SYNC ? "Refreshing catalog" :
            op == NET_OP_PKG_UPDATE ? "Updating " : "Installing ");
        put(name);
        put("\n");
        struct winsize ws;
        int inline_bar = sys_ioctl(1, TIOCGPTY, 0) == 1 &&
                         !sys_ioctl(1, TIOCGWINSZ, &ws) && ws.ws_col >= 48;
        int drawing = 0;
        for (;;) {
            rc = sys_net(NET_OP_PKG_WATCH, id, reply, OUT_CAP);
            /* Older kernels only implement the final blocking wait. */
            if (rc == -EINVAL_ || rc == -ENOSYS_) break;
            if (rc || !*reply) {
                if (drawing) put("\n");
                if (rc) return rc;
                break;
            }
            if (reply[0] == '[' && inline_bar) {
                for (char *p = reply; *p; p++) if (*p == '\n') *p = ' ';
                put("\r\033[K");
                put(reply);
                drawing = 1;
            } else {
                if (reply[0] == 'h') put("GET ");
                put(reply);
                put("\n");
            }
        }
    }
    rc = sys_net(NET_OP_WAIT, id, reply, OUT_CAP);
    if (rc || op == NET_OP_PKG_LIST) return rc;
    if (op == NET_OP_PKG_SYNC && str_eq(reply, "catalog synchronized")) return 0;
    if (op != NET_OP_PKG_SYNC) {
        const char *prefix = op == NET_OP_PKG_UPDATE ? "updated /bin/" : "installed /bin/";
        const char *p = reply;
        while (*prefix && *prefix == *p) { prefix++; p++; }
        if (!*prefix && str_eq(p, name)) return 0;
    }
    put(reply);
    return 1;
}

static int pkg_cli(int argc, char **argv, const char *version)
{
    const char *verb = argc > 1 ? argv[1] : "";
    const char *name = argc > 2 ? argv[2] : "";
    int query = str_eq(verb, "-Q") || str_eq(verb, "--query") || str_eq(verb, "query");
    int remove = str_eq(verb, "-R") || str_eq(verb, "--remove") || str_eq(verb, "remove");
    int refresh = str_eq(verb, "-Sy");
    int sync = refresh || str_eq(verb, "-S") || str_eq(verb, "--sync");
    int install = str_eq(verb, "install");
    int update = str_eq(verb, "update");
    int list = str_eq(verb, "-Sl") || str_eq(verb, "list") || str_eq(verb, "--list");
    if (str_eq(verb, "repo")) {
        if (argc == 2) {
            const char *paths[2] = {"/etc/pkg.conf", "/sd/pkg.conf"};
            for (int i = 0; i < 2; i++) {
                int f = sys_open(paths[i], O_RDONLY);
                if (f >= 0) {
                    char buf[160];
                    long n = sys_read(f, buf, sizeof buf - 1);
                    sys_close(f);
                    if (n > 0) {
                        buf[n] = 0;
                        put(buf);
                        return 0;
                    }
                }
            }
            put("no pkg.conf");
            return 0;
        }
        if (argc == 4 && str_eq(name, "set")) {
            const char *url = argv[3];
            char line[168];
            int len = 0;
            const char *pfx = "url=";
            while (*pfx) line[len++] = *pfx++;
            while (*url && len < (int)sizeof line - 2) line[len++] = *url++;
            line[len++] = '\n';
            line[len] = 0;

            const char *paths[2] = {"/etc/pkg.conf", "/sd/pkg.conf"};
            int last_err = 0;
            for (int i = 0; i < 2; i++) {
                int f = sys_open(paths[i], O_WRONLY | O_CREAT | O_TRUNC);
                if (f >= 0) {
                    long w = sys_write(f, line, len);
                    sys_close(f);
                    if (w == len) {
                        put("OK");
                        return 0;
                    }
                    last_err = (int)w;
                } else {
                    last_err = f;
                }
            }
            put("open failed: ");
            put_err(last_err);
            return 1;
        }
        put("Usage: pkg repo [set URL]");
        return 1;
    }
    if (argc == 2 && (str_eq(verb, "version") || str_eq(verb, "-V") || str_eq(verb, "--version"))) {
        put("pkg ");
        put(version);
        return 0;
    }
    int help = argc == 3 && pkg_help(name);
    if ((argc == 2 && str_eq(verb, "-Sh")) || (help && (sync || list || install || update))) {
        put("Usage: pkg -S NAME\n"
            "Install or update an app.\n"
            "  -l, --list  Show catalog\n"
            "Examples:\n"
            "  pkg -Sy  Refresh index\n  pkg -Sy hello\n"
            "  pkg -Sl 2\n"
            "  pkg -S hello");
        return 0;
    }
    if ((argc == 2 && str_eq(verb, "-Qh")) || (help && query)) {
        put("Usage: pkg -Q [NAME]\nShow installed versions.\nExample: pkg -Q pkg");
        return 0;
    }
    if ((argc == 2 && str_eq(verb, "-Rh")) || (help && remove)) {
        put("Usage: pkg -R NAME\nRemove an installed app.\nExample: pkg -R hello\n"
            "Removing a pkg update\nrestores built-in pkg.");
        return 0;
    }

    char reply[OUT_CAP];
    int rc;
    int target = argc == 3 && *name && name[0] != '-';
    if ((query && (argc == 2 || target)) || (remove && target)) {
        if (remove && pkg_logs()) { put("Removing /bin/"); put(name); put("\n"); }
        rc = (int)svc4(SYS_PKG, remove, (uintptr_t)name, (uintptr_t)reply, sizeof reply);
    } else {
        unsigned op;
        if (argc == 2 && refresh) {
            op = NET_OP_PKG_SYNC;
            name = "";
        } else if ((list && (argc == 2 || target)) ||
            (sync && !refresh && argc == 3 && (str_eq(name, "-l") || str_eq(name, "--list")))) {
            op = NET_OP_PKG_LIST;
            if (!list) name = "";
        } else if (target && (sync || install || update)) {
            op = update ? NET_OP_PKG_UPDATE : NET_OP_PKG_INSTALL;
        } else {
            put("Usage: pkg OP [NAME]\n"
                "  -Q, --query   Installed\n"
                "  -R, --remove  Remove\n"
                "  -S, --sync    Install\n"
                "  -Sy [NAME]    Refresh\n"
                "  -Sl [PAGE]    Catalog\n"
                "  -V, --version\n"
                "  -h, --help\n"
                "Try pkg -Sh for examples.");
            return !(argc == 2 && pkg_help(verb));
        }
        if (refresh && target) {
            rc = pkg_transfer(NET_OP_PKG_SYNC, "", 0, reply);
            if (rc) { if (rc < 0) put_err(rc); return 1; }
            if (pkg_logs()) put("catalog synchronized\n");
        }
        rc = pkg_transfer(op, name, sync && op == NET_OP_PKG_INSTALL, reply);
        if (rc > 0) return 1;
        if (!rc && op == NET_OP_PKG_LIST && !str_eq(verb, "list"))
            for (char *s = reply; *s; ++s)
                if (*s == ' ')
                    *s = '\n';
    }
    if (rc < 0) {
        if (rc == -ENODATA_) put("No index. Run pkg -Sy");
        else put_err(rc);
        return 1;
    }
    put(reply);
    return 0;
}
