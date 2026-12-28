/* Shared CLI for the resident bootstrap and installable pkg executable. */
#pragma once
#include "user.h"
#include "pios/bin.h"
#include "pios/release.h"

enum { PKG_VERSION_CAP = 10 };

static const char *pkg_after_prefix(const char *s, const char *prefix)
{
    while (*prefix) if (*s++ != *prefix++) return 0;
    return s;
}

static int pkg_queued(const char *s)
{
    s = pkg_after_prefix(s, "queued ");
    return s && text_len(s) == 8;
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
    if (str_eq(name,"kernel") && str_eq(reply,"kernel queued")) return 0;
    if (op != NET_OP_PKG_SYNC) {
        const char *prefix = op == NET_OP_PKG_UPDATE ? "updated /bin/" : "installed /bin/";
        const char *p = pkg_after_prefix(reply, prefix);
        if (p && str_eq(p, name)) return 0;
    }
    return 1;
}

static int pkg_installed_version(const char *name, char *version)
{
    char reply[OUT_CAP];
    int rc = (int)svc4(SYS_PKG, 0, (uintptr_t)name, (uintptr_t)reply, sizeof reply);
    if (rc) return rc < 0 ? rc : -EIO_;
    const char *p = pkg_after_prefix(reply, name);
    if (!p || *p++ != ' ' || !*p || text_len(p) >= PKG_VERSION_CAP)
        return -EIO_;
    copy_str(version, p);
    return 0;
}

static void pkg_print_change(const char *reply, const char *previous, const char *installed)
{
    put(reply);
    put(" ");
    if (reply[0] == 'u') {
        put(previous);
        put(" -> ");
    }
    put(installed);
}

static void pkg_error(int rc, const char *reply)
{
    if (rc == -ENODATA_) put("No index. Run pkg -Sy");
    else if (rc < 0) put_err(rc);
    else put(reply);
}

static int pkg_version_parts(const char *p, unsigned parts[3])
{
    if (text_len(p) >= PKG_VERSION_CAP) return 0;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned n = 0;
        if (*p < '0' || *p > '9') return 0;
        do { n = n * 10 + *p++ - '0'; } while (*p >= '0' && *p <= '9');
        parts[i] = n;
        if (*p != (i == 2 ? 0 : '.')) return 0;
        if (i != 2) ++p;
    }
    return 1;
}

static int pkg_name_ok(const char *p)
{
    if (*p < 'a' || *p > 'z' || text_len(p) > BIN_NAME) return 0;
    for (; *p; ++p)
        if ((*p < 'a' || *p > 'z') && (*p < '0' || *p > '9') && *p != '-') return 0;
    return 1;
}

static int pkg_ordered(const char *name, const char *last)
{
    while (*name && *name == *last) { ++name; ++last; }
    return *name > *last;
}

/* Copy one catalog page number or validate the kernel's next= marker.
 * Signed catalogs use decimal page arguments, not installed-list offsets. */
static void pkg_page_arg(unsigned page, char *arg)
{
    char digits[10];
    unsigned n = 0;
    do { digits[n++] = '0' + page % 10; page /= 10; } while (page);
    while (n) *arg++ = digits[--n];
    *arg = 0;
}

static unsigned pkg_next_page(const char *p)
{
    unsigned n = 0;
    if (*p == '0') return 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9' || n >= 100000) return 0;
        n = n * 10 + *p - '0';
    }
    return n;
}

struct pkg_upgrade_result { unsigned updated, failed; };

/* Returns nonzero if continuing the batch would be misleading: a canceled
 * transfer or a concurrent change that invalidated the checked version. */
static int pkg_upgrade_one(const char *name, const char *offer, const unsigned want[3],
                           struct pkg_upgrade_result *result)
{
    char previous[PKG_VERSION_CAP], installed[PKG_VERSION_CAP] = "unknown";
    char reply[OUT_CAP];
    int rc = pkg_installed_version(name, previous);
    if (rc == -ENOENT_) return 0;
    if (!rc) {
        unsigned have[3];
        if (!pkg_version_parts(previous, have)) {
            put("Skipped /bin/"); put(name); put(": unknown installed version\n");
            return 0;
        }
        unsigned i = 0;
        while (i < 3 && want[i] == have[i]) ++i;
        if (i == 3 || want[i] < have[i]) return 0;
        /* Do not fall back to installing if another session removes it. */
        rc = pkg_transfer(NET_OP_PKG_UPDATE, name, 0, reply);
    }
    if (rc) {
        ++result->failed;
        put("Failed /bin/"); put(name); put(": ");
        pkg_error(rc, reply);
        put("\n");
        return rc == -EINTR_ || (rc > 0 && str_eq(reply, "ECANCELED"));
    }
    int verified = !pkg_installed_version(name, installed) && str_eq(installed, offer);
    pkg_print_change(reply, previous, installed);
    put("\n");
    if (verified) {
        ++result->updated;
        return 0;
    }
    ++result->failed;
    put("Unexpected installed version; stopping upgrade.\n");
    return 1;
}

static int boot_info(struct boot_status *s)
{
    return svc3(SYS_BOOTCTL,BOOT_STATUS,(unsigned)(uintptr_t)s,0);
}

static int boot_wait(struct boot_status *s)
{
    const char *names[]={"Idle","Checking","Erasing","Writing","Verifying",
                         "Rollback","Pending reboot","Retired","Failed"};
    unsigned last=0;
    for (;;) {
        int rc=boot_info(s);
        if(rc) return rc;
        unsigned progress=1000*s->phase+s->percent/10;
        if(progress!=last && s->phase<=UPDATE_FAILED){
            put(names[s->phase]);
            if(s->phase>=UPDATE_CHECK && s->phase<=UPDATE_ROLLBACK){
                put(" "); put_uint(s->percent); put("%");
            }
            put("\n");
            last=progress;
        }
        if(s->phase==UPDATE_FAILED) return -EIO_;
        if(s->phase<UPDATE_CHECK || s->phase>UPDATE_ROLLBACK) return 0;
        svc3(SYS_SLEEP_MS,200,0,0);
    }
}

static void upgrade_kernel(unsigned release,struct pkg_upgrade_result *result)
{
    struct boot_status s;
    char reply[OUT_CAP]="";
    int rc=boot_info(&s);
    if(!rc){
        if(release<=s.version[s.running]) return;
        if(release<=s.version[1-s.running]){
            put(s.state[1-s.running]==1 ? "Kernel pending reboot\n" : "Kernel previously tried\n");
            return;
        }
        rc=pkg_transfer(NET_OP_PKG_UPDATE,"kernel",0,reply);
        if(!rc){
            rc=boot_wait(&s);
            if(!rc && s.phase==UPDATE_PENDING && s.version[1-s.running]==release){
                ++result->updated;
                return;
            }
            if(!rc) rc=-EIO_;
        }
    }
    put("Kernel: "); pkg_error(rc,reply); put("\n");
    ++result->failed;
}

static int pkg_upgrade_all(void)
{
    char catalog[OUT_CAP], last[BIN_NAME + 1] = "", manager[PKG_VERSION_CAP] = "";
    struct pkg_upgrade_result result = {0};
    unsigned kernel=0;
    /* A successful refresh proves this kernel has a signed source. Do not
     * send bulk updates through the unsigned development bridge. */
    int rc = pkg_transfer(NET_OP_PKG_SYNC, "", 0, catalog);
    if (rc) {
        if (rc == -EINVAL_ || rc == -ENOSYS_) put("Signed catalog required");
        else pkg_error(rc, catalog);
        return 1;
    }
    if (pkg_logs()) put("catalog synchronized\n");

    unsigned page = 1;
    for (;;) {
        char arg[11];
        pkg_page_arg(page, arg);
        rc = sys_net(NET_OP_PKG_LIST, arg, catalog, sizeof catalog);
        if (rc) {
            put("Catalog failed: "); pkg_error(rc, catalog); put("\n");
            ++result.failed;
            goto summary;
        }
        if (str_eq(catalog, "(empty)") && page == 1) break;
        unsigned next = 0, entries = 0;
        char *s = catalog;
        while (*s) {
            char *token = s;
            while (*s && *s != ' ') ++s;
            if (*s) *s++ = 0;
            const char *more = pkg_after_prefix(token, "next=");
            if (more) {
                next = pkg_next_page(more);
                if (!entries || *s || next != page + 1) goto invalid;
                break;
            }
            char *version = token;
            while (*version && *version != '@') ++version;
            if (!*version) goto invalid;
            *version++ = 0;
            unsigned want[3];
            if (!pkg_name_ok(token) || !pkg_ordered(token, last) ||
                !pkg_version_parts(version, want)) goto invalid;
            copy_str(last, token);
            ++entries;
            if (str_eq(token,"kernel")) {
                kernel=release_id(want[0],want[1],want[2]);
                if(!kernel) goto invalid;
            } else if (str_eq(token, "pkg")) copy_str(manager, version);
            else if (pkg_upgrade_one(token, version, want, &result)) goto summary;
        }
        if (!entries) goto invalid;
        if (!next) break;
        page = next;
    }
    if (*manager) {
        unsigned want[3];
        if (pkg_version_parts(manager, want))
            pkg_upgrade_one("pkg", manager, want, &result);
    }
    if(kernel && !result.failed) upgrade_kernel(kernel,&result);
    goto summary;
invalid:
    put("Invalid catalog page "); put_uint(page);
    put("\n");
    ++result.failed;
summary:
    if (!result.updated && !result.failed) put("Nothing to update");
    else {
        put("Updated: "); put_uint(result.updated);
        put(", failed: "); put_uint(result.failed);
    }
    return result.failed != 0;
}

static int pkg_cli(int argc, char **argv, const char *version)
{
    const char *verb = argc > 1 ? argv[1] : "";
    const char *name = argc > 2 ? argv[2] : "";
    int query = str_eq(verb, "-Q") || str_eq(verb, "--query") || str_eq(verb, "query");
    int remove = str_eq(verb, "-R") || str_eq(verb, "--remove") || str_eq(verb, "remove");
    int refresh = str_eq(verb, "-Sy");
    int upgrade_all = str_eq(verb, "-Syu");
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
    if ((argc == 2 && str_eq(verb, "-Sh")) || (help && (sync || list || install || update || upgrade_all))) {
        put("Usage: pkg -S NAME\n"
            "Install or update an app.\n"
            "  -l, --list  Show catalog\n"
            "Examples:\n"
            "  pkg -Sy  Refresh index\n  pkg -Sy hello\n"
            "  pkg -Syu Apps + kernel\n"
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
    if (upgrade_all && argc == 2) return pkg_upgrade_all();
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
                "  -Sy [NAME]  Refresh\n"
                "  -Syu        Upgrade\n"
                "  -Sl [PAGE]  Catalog\n"
                "  -V, --version\n"
                "  -h, --help\n"
                "Examples: pkg -Sh");
            return !(argc == 2 && pkg_help(verb));
        }
        if (refresh && target) {
            rc = pkg_transfer(NET_OP_PKG_SYNC, "", 0, reply);
            if (rc) { pkg_error(rc, reply); return 1; }
            if (pkg_logs()) put("catalog synchronized\n");
        }
        if(target && str_eq(name,"kernel") && (op==NET_OP_PKG_INSTALL || op==NET_OP_PKG_UPDATE)){
            rc=pkg_transfer(NET_OP_PKG_UPDATE,name,0,reply);
            if(rc){ pkg_error(rc,reply); return 1; }
            struct boot_status s;
            rc=boot_wait(&s);
            if(rc){ pkg_error(rc,""); return 1; }
            return s.phase!=UPDATE_PENDING;
        }
        char previous[PKG_VERSION_CAP] = "unknown", installed[PKG_VERSION_CAP] = "unknown";
        int change = op == NET_OP_PKG_INSTALL || op == NET_OP_PKG_UPDATE;
        if (change) pkg_installed_version(name, previous);
        rc = pkg_transfer(op, name, sync && op == NET_OP_PKG_INSTALL, reply);
        if (rc > 0) { pkg_error(rc, reply); return 1; }
        if (!rc && change) {
            pkg_installed_version(name, installed);
            pkg_print_change(reply, previous, installed);
            return 0;
        }
        if (!rc && op == NET_OP_PKG_LIST && !str_eq(verb, "list"))
            for (char *s = reply; *s; ++s)
                if (*s == ' ')
                    *s = '\n';
    }
    if (rc < 0) {
        pkg_error(rc, reply);
        return 1;
    }
    put(reply);
    return 0;
}
