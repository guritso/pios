#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/bin.h"
#include "pios/fd.h"
#include "pios/proc.h"
#include "pios/storage.h"

int vfs_lookup(const char *base, const char *in, char *rooted, char *native);
static int path_base(const char *base, const char *s, char *p);

static const char *const roots[] = {"/tmp", "/sd", "/internal", "/stock", "/run"};
#ifndef __arm__
static char cwd[2][PATH_CAP] = {"/tmp", "/tmp"};
#endif

const char *fs_error(FRESULT rc)
{
    static const char *const errors[] = {"OK",        "EIO",    "EIO",    "ENODEV",  "ENOENT",
                                         "ENOENT",    "EINVAL", "EACCES", "EEXIST",  "EBADF",
                                         "EROFS",     "ENODEV", "ENODEV", "ENOTFAT", "EIO",
                                         "ETIMEDOUT", "EBUSY",  "ENOMEM", "EMFILE",  "EINVAL"};
    return (unsigned)rc < sizeof errors / sizeof errors[0] ? errors[rc] : "EIO";
}

int fs_errno(FRESULT rc)
{
    switch (rc) {
    case FR_OK:
        return 0;
    case FR_NO_FILE:
    case FR_NO_PATH:
        return -ENOENT_;
    case FR_INVALID_NAME:
    case FR_INVALID_PARAMETER:
        return -EINVAL_;
    case FR_DENIED:
        return -EACCES_;
    case FR_EXIST:
        return -EEXIST_;
    case FR_WRITE_PROTECTED:
        return -EROFS_;
    case FR_NOT_READY:
        return -ENODEV_;
    case FR_NO_FILESYSTEM:
        return -ENOTFAT_;
    case FR_TIMEOUT:
    case FR_LOCKED:
        return -EAGAIN_;
    case FR_NOT_ENOUGH_CORE:
    case FR_TOO_MANY_OPEN_FILES:
        return -ENOMEM_;
    case FR_INVALID_OBJECT:
    case FR_INVALID_DRIVE:
        return -EBADF_;
    default:
        return -EIO_;
    }
}

const char *errno_text(int err)
{
    if (err > 0)
        err = -err;
    switch (-err) {
    case 0:
        return "OK";
    case EPERM_:
        return "EPERM";
    case ENOENT_:
        return "ENOENT";
    case EINTR_:
        return "EINTR";
    case EIO_:
        return "EIO";
    case E2BIG_:
        return "E2BIG";
    case EBADF_:
        return "EBADF";
    case ECHILD_:
        return "ECHILD";
    case EAGAIN_:
        return "EAGAIN";
    case ENOMEM_:
        return "ENOMEM";
    case EACCES_:
        return "EACCES";
    case EFAULT_:
        return "EFAULT";
    case EBUSY_:
        return "EBUSY";
    case EEXIST_:
        return "EEXIST";
    case EXDEV_:
        return "EXDEV: use cp";
    case ENODEV_:
        return "ENODEV";
    case ENOTDIR_:
        return "ENOTDIR";
    case EISDIR_:
        return "EISDIR";
    case EINVAL_:
        return "EINVAL";
    case EMFILE_:
        return "EMFILE";
    case ENOSPC_:
        return "ENOSPC";
    case EROFS_:
        return "EROFS";
    case EPIPE_:
        return "EPIPE";
    case ENAMETOOLONG_:
        return "ENAMETOOLONG";
    case ENOSYS_:
        return "ENOSYS";
    case ENOTEMPTY_:
        return "ENOTEMPTY";
    case ENODATA_:
        return "ENODATA: clock";
    case ENETDOWN_:
        return "ENETDOWN";
    case ETIMEDOUT_:
        return "ETIMEDOUT";
    case ENOTFAT_:
        return "ENOTFAT";
    default:
        return "EIO";
    }
}

int vfs_canon(const char *base, const char *in, char *rooted)
{
    return path_base(base && *base ? base : "/tmp", in, rooted);
}

/* Treat the shell as a namespace boundary. Never let user-supplied drive
 * prefixes or FAT aliases for trailing dots escape the selected mount. */
static int path_base(const char *base, const char *s, char *p)
{
    strcpy(p, *s == '/' ? "/" : base);
    while (*s) {
        if (*s == '/') {
            s++;
            continue;
        }
        const char *start = s;
        while (*s && *s != '/') {
            if ((unsigned char)*s < 32 || (unsigned char)*s > 126 || strchr("\\:*?\"<>|", *s))
                return 0;
            s++;
        }
        unsigned n = s - start;
        if (n == 1 && start[0] == '.')
            continue;
        if (n == 2 && start[0] == '.' && start[1] == '.') {
            char *end = strrchr(p, '/');
            if (end == p)
                p[1] = 0;
            else
                *end = 0;
            continue;
        }
        if (start[n - 1] == '.' || start[n - 1] == ' ' || strlen(p) + n + 2 > PATH_CAP)
            return 0;
        if (p[1])
            strcat(p, "/");
        char *tail = p + strlen(p);
        memcpy(tail, start, n);
        tail[n] = 0;
    }
    /* One executable namespace, including on recovery boots without SD. */
    if (!strncmp(p,"/usr/bin",8) && (!p[8] || p[8]=='/'))
        memmove(p,p+4,strlen(p+4)+1);
    else if (!strncmp(p,"/lib",4) && (!p[4] || p[4]=='/')) {
        size_t n=strlen(p);
        if (n+4 >= PATH_CAP) return 0;
        memmove(p+4,p,n+1);
        memcpy(p,"/usr",4);
    } else if (!strcmp(p,"/swap")) strcpy(p,"/sd/swap");
    return 1;
}

static const char *const sd_roots[] = {
    "/etc", "/root", "/home", "/boot", "/var", "/usr", "/mnt"
};

static int sd_root(const char *p)
{
    for (unsigned i=0;i<sizeof sd_roots/sizeof *sd_roots;i++) {
        if (!strcmp(p,sd_roots[i]))
            return 1;
    }
    return 0;
}

static int mount_root_path(const char *p)
{
    if (sd_root(p)) return 1;
    for (unsigned d=0;d<FF_VOLUMES;++d)
        if (!strcmp(p,roots[d])) return 1;
    return 0;
}

static int tmp_path(const char *p)
{
    return !strncmp(p,"/tmp",4) && (!p[4] || p[4] == '/');
}

/* FatFs short names are case-insensitive. While the alias is mounted,
 * allow its users to write through /tmp only; standard FatFs directory
 * handle locks alone do not prevent an ancestor rename. */
int vfs_tmp_protected(const char *rooted)
{
    const char *p=!strncmp(rooted,"/sd/",4)?rooted+3:rooted;
    /* /var/lib also contains persistent, writable service state. Only the
     * package store (not its siblings) belongs to the trusted installer. */
    const char *protected[] = {"/usr", "/var/lib/pkg", "/boot"};
    for (unsigned i=0;i<sizeof protected/sizeof *protected;i++) {
        unsigned j=0;
        while (protected[i][j]) {
            char c=p[j];
            if (c>='A' && c<='Z') c+='a'-'A';
            if (c!=protected[i][j]) break;
            j++;
        }
        if (!protected[i][j] && (!p[j] || p[j]=='/')) return 1;
    }
    return (tmp_sd_path() || tmp_mount_pending() || tmp_cleanup_pending()) && tmp_sd_reserved(rooted);
}

/* FAT directory locks do not pin all ancestors. Allow creating a missing
 * /var or /var/lib, never renaming/overwriting them through either view. */
static int name_is(const char *a,const char *b)
{
    for (;*a && *b;a++,b++) {
        char c=*a;
        if (c>='A' && c<='Z') c+='a'-'A';
        if (c!=*b) return 0;
    }
    return !*a && !*b;
}

int vfs_mutation_protected(const char *p)
{
    if (vfs_tmp_protected(p)) return 1;
    if (name_is(p,"/run/user") || name_is(p,"/run/user/0")) return 1;
    if (!strncmp(p,"/sd/",4)) p+=3;
    return name_is(p,"/var") || name_is(p,"/var/lib");
}

static int first_component(const char *p,const char *name)
{
    while (*name) {
        char c=*p++;
        if (c>='A' && c<='Z') c+='a'-'A';
        if (c!=*name++) return 0;
    }
    return !*p || *p=='/';
}

int tmp_sd_reserved(const char *p)
{
    return !strncmp(p,"/sd/",4) &&
        (first_component(p+4,"tmp") || first_component(p+4,"pios-tmp"));
}

const char *vfs_virtual_root(unsigned index)
{
    static const char *const names[]={"tmp","internal","stock","proc","bin","dev","run","lib"};
    return index<sizeof names/sizeof *names ? names[index] : NULL;
}

/* FAT case variants must never bypass a virtual mount. */
int vfs_card_root_entry(const char *name)
{
    if (!*name || first_component(name,"sd") || first_component(name,"pios-tmp")) return 0;
    for (unsigned i=0;vfs_virtual_root(i);i++)
        if (first_component(name,vfs_virtual_root(i))) return 0;
    return 1;
}

/* Positive if mapped, zero for a missing volume, errno for overflow
 * when the temporary volume has a longer native backing path. */
static int drive(const char *p, char *native)
{
    if (!strncmp(p,"/run",4) && (!p[4] || p[4]=='/')) {
        int rc=run_prepare_user(0);
        if (rc) return rc;
    } else if (!strncmp(p,"/var/tmp",8) && (!p[8] || p[8]=='/')) {
        int rc=sd_prepare_var_tmp();
        if (rc) return rc;
    }
    if (p[0]=='/' && vfs_card_root_entry(p+1)) {
        if (strlen(p)+2 >= PATH_CAP) return -ENAMETOOLONG_;
        strcpy(native,"1:");
        strcat(native,p);
        return 1;
    }
    for (unsigned d = 0; d < FF_VOLUMES; d++) {
        unsigned n = strlen(roots[d]);
        if (!strncmp(p, roots[d], n) && (!p[n] || p[n] == '/')) {
            const char *tmp=d == RAM ? tmp_sd_path() : NULL;
            if (tmp) {
                if (strlen(tmp)+strlen(p+n) >= PATH_CAP) return -ENAMETOOLONG_;
                strcpy(native,tmp);
                strcat(native,p+n);
                return 1;
            }
            native[0] = '0' + d;
            native[1] = ':';
            strcpy(native + 2, p[n] ? p + n : "/");
            return 1;
        }
    }
    return 0;
}

#ifndef __arm__
static int number(const char *s, unsigned *n)
{
    *n = 0;
    while (*s) {
        unsigned c = *s++ - '0';
        if (c > 9 || *n > (UINT32_MAX - c) / 10)
            return 0;
        *n = *n * 10 + c;
    }
    return 1;
}
#endif

static void cwd_for(enum terminal tty, char *out)
{
#ifdef __arm__
    proc_shell_cwd((int)tty, out, PATH_CAP);
#else
    strcpy(out, cwd[tty]);
#endif
}

static int path(enum terminal tty, const char *s, char *p)
{
    char base[PATH_CAP];
    cwd_for(tty, base);
    return path_base(base, s, p);
}

int vfs_lookup(const char *base, const char *in, char *rooted, char *native)
{
    if (!in || !*in || !path_base(base && *base ? base : "/tmp", in, rooted))
        return -EINVAL_;
    if (!strcmp(rooted, "/"))
        return -EISDIR_;
    int rc=drive(rooted,native);
    return rc > 0 ? 0 : rc ? rc : -ENOENT_;
}

#ifndef __arm__
static const char *list(const char *name, unsigned skip, int ordinary, char *out)
{
    DIR dir;
    FILINFO info;
    int root=!name;
    unsigned i=0, len=0;
    *out=0;
    if (root) {
        while (vfs_virtual_root(i)) {
            if (i>=skip) len+=sprintf(out+len,"/%s ",vfs_virtual_root(i));
            i++;
        }
        name="1:/";
    }
    FRESULT rc=f_opendir(&dir,name);
    if (root && (rc==FR_NOT_READY || rc==FR_NO_FILESYSTEM)) return NULL;
    if (rc) return fs_error(rc);
    while (!(rc = f_readdir(&dir, &info)) && *info.fname) {
        if (root && !vfs_card_root_entry(info.fname)) continue;
        if (i++ < skip)
            continue;
        char *s = info.fname;
        if (strlen(s) > 120 && *info.altname)
            s = info.altname;
        if (strlen(s) > 120)
            strcpy(s + 117, "...");
        for (char *q = s; *q; q++)
            if ((unsigned char)*q > 126 || *q < 32)
                *q = '?';
        if (len + strlen(s) + 24 >= MSG) {
            sprintf(out + len, "[offset %u]", i - 1);
            break;
        }
        len += sprintf(out + len, "%s%s\n", s, info.fattrib & AM_DIR ? "/" : "");
    }
    FRESULT closed = f_closedir(&dir);
    if (!rc) rc = closed;
    if (len && out[strlen(out) - 1] == '\n')
        out[strlen(out) - 1] = 0;
    if (!*out && !rc)
        strcpy(out, ordinary && !i ? ".." : "(empty)");
    return rc ? fs_error(rc) : NULL;
}

static const char *read_text(const char *name, unsigned offset, char *out)
{
    FIL file;
    UINT n = 0;
    FRESULT rc = f_open(&file, name, FA_READ);
    if (rc)
        return fs_error(rc);
    if (offset > f_size(&file))
        rc = FR_INVALID_PARAMETER;
    else if (offset)
        rc = f_lseek(&file, offset);
    if (!rc)
        rc = f_read(&file, out, MSG - 24, &n);
    for (unsigned i = 0; i < n; i++)
        if (out[i] != '\n' && (out[i] < 32 || (unsigned char)out[i] > 126))
            out[i] = '.';
    out[n] = 0;
    if (!rc && !f_eof(&file))
        sprintf(out + n, "\n[offset %u]", offset + n);
    FRESULT end = f_close(&file);
    return rc || end ? fs_error(rc ? rc : end) : NULL;
}
#endif

#ifndef __arm__
static const char *write_text(const char *name, const char *data)
{
    FIL file;
    FRESULT rc = f_open(&file, name, FA_WRITE | FA_OPEN_ALWAYS);
    if (rc)
        return fs_error(rc);
    UINT n = 0, len = strlen(data);
    rc = f_write(&file, data, len, &n);
    if (!rc && n == len)
        rc = f_truncate(&file);
    FRESULT end = f_close(&file);
    if (rc || end)
        return fs_error(rc ? rc : end);
    return n == len ? "OK" : "ENOSPC";
}
#endif

/* FatFs does not reject a directory move into its own descendant.
 * Compare cluster identities, including case-insensitive and 8.3 aliases. */
static int descendant(const char *src, char *dest)
{
    DIR dir;
    if (f_opendir(&dir, src))
        return 1;
    DWORD cluster = dir.obj.sclust;
    f_closedir(&dir);
    for (char *q = dest + 3; *q; q++)
        if (*q == '/') {
            *q = 0;
            FRESULT rc = f_opendir(&dir, dest);
            *q = '/';
            if (rc)
                return 1;
            int match = dir.obj.sclust == cluster;
            f_closedir(&dir);
            if (match)
                return 1;
        }
    return 0;
}

#ifndef __arm__
static const char *move_copy(const char *src, char *dest, int move)
{
    FILINFO info;
    FRESULT rc = f_stat(src, &info);
    if (rc)
        return fs_error(rc);
    int directory = info.fattrib & AM_DIR;
    if (directory && !move)
        return "EISDIR";
    if (move && *src == '0' + STOCK)
        return "EROFS";
    if (*dest == '0' + STOCK)
        return "EROFS";
    rc = dest[3] ? f_stat(dest, &info) : FR_OK;
    if (!rc && (!dest[3] || (info.fattrib & AM_DIR))) {
        const char *base = strrchr(src, '/') + 1;
        if (strlen(dest) + strlen(base) + 2 > PATH_CAP)
            return "ENAMETOOLONG";
        if (dest[3])
            strcat(dest, "/");
        strcat(dest, base);
        rc = f_stat(dest, &info);
    }
    if (!rc)
        return "EEXIST";
    if (rc != FR_NO_FILE)
        return fs_error(rc);
    if (move && *src == *dest) {
        if (directory && descendant(src, dest))
            return "EINVAL";
        return fs_error(f_rename(src, dest));
    }
    if (directory || (move && *src == '0' + SD))
        return "EXDEV: use cp";
    return copy_start(src, dest, move);
}
#endif

static char *word(char **cursor)
{
    char *p = *cursor, *start = p;
    if (*p == '"') {
        start = ++p;
        while (*p && *p != '"')
            p++;
        if (!*p || (p[1] && p[1] != ' '))
            return NULL;
        *p++ = 0;
    } else {
        while (*p && *p != ' ')
            p++;
        if (*p)
            *p++ = 0;
    }
    while (*p == ' ')
        p++;
    *cursor = p;
    return start;
}

/* Keep only the common prefix and a screenful of choices. */
struct matches {
    const char *prefix;
    char common[FF_MAX_LFN + 1];
    char *choices;
    unsigned count;
    int directory;
};

static char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

static void candidate(struct matches *m, const char *name, int directory)
{
    for (unsigned i = 0; m->prefix[i]; i++)
        if (lower_ascii(m->prefix[i]) != lower_ascii(name[i]))
            return;
    for (const char *p = name; *p; p++)
        if ((unsigned char)*p > 126 || *p < 32)
            return;
    if (!m->count++) {
        strcpy(m->common, name);
        m->directory = directory;
    } else {
        unsigned i = 0;
        while (m->common[i] && lower_ascii(m->common[i]) == lower_ascii(name[i]))
            i++;
        m->common[i] = 0;
    }
    unsigned n = strlen(m->choices);
    if (n + strlen(name) + 6 < MSG)
        sprintf(m->choices + n, "%s%s%s", n ? " " : "", name, directory ? "/" : "");
    else if (n + 4 < MSG)
        strcat(m->choices, " ...");
}

static const char *find_names(int tty, struct matches *m, char *parent, int dirs)
{
    char full[PATH_CAP], native[PATH_CAP];
    if (!path(tty, parent, full))
        return "EINVAL";
    int root=!strcmp(full,"/");
    if (root) {
        for (unsigned i=0;vfs_virtual_root(i);i++)
            candidate(m,vfs_virtual_root(i),1);
        strcpy(native,"1:/");
    } else if (!strcmp(full, "/bin")) {
        for (unsigned i = 0; !dirs && bin_name(i); ++i) candidate(m, bin_name(i), 0);
        return NULL;
    }
    if (!strcmp(full, "/proc")) {
        static const char *const nodes[] = {"version", "uptime", "meminfo", "tasks",
                                            "net",     "kmsg", "console-actions", "battery", "charger",
#ifdef PIOS_PAN
                                            "audio",
#endif
                                            NULL};
        for (unsigned i = 0; !dirs && nodes[i]; i++)
            candidate(m, nodes[i], 0);
        return NULL;
    }
    int mapping=root?1:drive(full,native);
    if (mapping<=0) return mapping ? errno_text(mapping) : "ENOENT";
    fs_init();
    DIR dir;
    FILINFO info;
    FRESULT rc = f_opendir(&dir, native);
    if (rc)
        return root ? NULL : fs_error(rc);
    unsigned scanned = 0;
    while (!(rc = f_readdir(&dir, &info)) && *info.fname) {
        if (++scanned > 256)
            break;
        if (root && !vfs_card_root_entry(info.fname)) continue;
        int isdir = info.fattrib & AM_DIR;
        if (!dirs || isdir)
            candidate(m, info.fname, isdir);
    }
    f_closedir(&dir);
    if (rc)
        return fs_error(rc);
    return scanned > 256 ? "Tab: >256 entries" : NULL;
}

/* Edit only the last token. Never execute or replace a partial scan. */
void complete_tty(int tty, char *line, char *choices, const char *const *commands)
{
    *choices = 0;
    char buf[LINE];
    strcpy(buf, line);
    char *arg = strchr(buf, ' ');
    struct matches m = {.choices = choices};
    if (!arg) {
        m.prefix = buf;
        while (*commands)
            candidate(&m, *commands++, 0);
        /* Stream every installed command; the choices display may be bounded,
         * but the match set must not be truncated by a pointer array. */
        const char *name;
        for (unsigned i = 0; (name = bin_name(i)); ++i)
            candidate(&m, name, 0);
        if (m.count == 1) {
            strcpy(line, m.common);
            strcat(line, " ");
        } else if (m.count)
            strcpy(line, m.common);
    } else {
        *arg++ = 0;
        int pair = !strcmp(buf, "cp") || !strcmp(buf, "mv");
        int dirs = !strcmp(buf, "cd") || !strcmp(buf, "rmdir") || !strcmp(buf, "mount") ||
                   !strcmp(buf, "umount");
        if (!pair && !dirs && strcmp(buf, "ls") && strcmp(buf, "cat") && strcmp(buf, "write") &&
            strcmp(buf, "touch") && strcmp(buf, "mkdir") && strcmp(buf, "rm"))
            return;
        while (*arg == ' ')
            arg++;
        char *cursor = arg;
        if (word(&cursor) && cursor > arg && line[cursor - buf - 1] == ' ') {
            if (!pair)
                return;
            arg = cursor;
        }
        strcpy(arg, line + (arg - buf));
        int quoted = *arg == '"';
        char *token = arg + quoted;
        if (strchr(token, '"') || (!quoted && strchr(token, ' ')))
            return;
        char *slash = strrchr(token, '/');
        char *base = slash ? slash + 1 : token;
        char prefix[LINE];
        strcpy(prefix, base);
        *base = 0;
        m.prefix = prefix;
        const char *error = find_names(tty, &m, token, dirs);
        if (error) {
            strcpy(choices, error);
            return;
        }
        if (!m.count || (m.count > 1 && strlen(m.common) <= strlen(prefix)))
            return;
        quoted |= strchr(m.common, ' ') != NULL;
        const char *suffix = m.count > 1   ? ""
                             : m.directory ? (quoted ? "/\"" : "/")
                             : quoted      ? "\" "
                                           : " ";
        unsigned offset = arg - buf;
        if (offset + quoted + strlen(token) + strlen(m.common) + strlen(suffix) >= LINE) {
            strcpy(choices, "ENAMETOOLONG");
            return;
        }
        sprintf(line + offset, "%s%s%s%s", quoted ? "\"" : "", token, m.common, suffix);
    }
    if (m.count == 1)
        *choices = 0;
}

void complete_local(char *line, char *choices, const char *const *commands)
{
    complete_tty(TTY_LOCAL, line, choices, commands);
}

#ifndef __arm__
static const char *dispatch(enum terminal tty, const char *cmd, char *arg, char *out)
{
#define IS(x) (!strcmp(cmd, x))
    char full[PATH_CAP], src[PATH_CAP], dst[PATH_CAP];
    if (IS("pwd"))
        return cwd[tty];
    if (IS("mount") && !*arg) {
        mount_status(out);
        return NULL;
    }
    if (IS("jobs")) {
        copy_status(out);
        return NULL;
    }
    if (IS("umount")) {
        return errno_text(vfs_umount(arg));
    }
    while (*arg == ' ')
        arg++;
    char *first = word(&arg);
    if (!first || (!*first && !IS("ls")) || !path(tty, first, full))
        return "EINVAL";
    if (IS("ls") && !strcmp(full, "/")) {
        unsigned offset;
        return number(arg,&offset) ? list(NULL,offset,0,out) : "EINVAL";
    }
    if (IS("ls") && !strcmp(full, "/proc"))
        return "version uptime meminfo tasks net kmsg console-actions battery charger";
    if (IS("ls") && !strcmp(full, "/bin")) {
        unsigned pos;
        if (!number(arg, &pos)) return "EINVAL";
        if (!bin_name(pos)) return "(empty)";
        out[0] = 0;
        const char *entry;
        for (; (entry = bin_name(pos)); pos++) {
            if (strlen(out) + strlen(entry) + 24 >= MSG) {
                sprintf(out + strlen(out), "\n[offset %u]", pos);
                break;
            }
            if (*out) strcat(out, "\n");
            strcat(out, entry);
        }
        return NULL;
    }
    if (IS("cat") && bin_path(full)) {
        struct bin_image *image = bin_lookup(full);
        unsigned offset, n = 0;
        if (!image) return "ENOENT";
        if (!number(arg, &offset) || offset > image->size) return "EINVAL";
        unsigned limit = image->size - offset;
        if (limit > MSG - 24) limit = MSG - 24;
        int rc = bin_read(image, offset, out, limit);
        if (rc) return errno_text(rc);
        for (; n < limit; ++n) {
            unsigned c = (unsigned char)out[n];
            out[n] = (c >= 32 && c <= 126) || c == '\n' ? c : '.';
        }
        offset += n;
        out[n] = 0;
        if (offset < image->size) sprintf(out+n, "\n[offset %u]", offset);
        return NULL;
    }
    if (IS("cd") && (!strcmp(full, "/") || !strcmp(full, "/bin"))) {
        strcpy(cwd[tty], full);
        return "OK";
    }
    if (bin_path(full)) return "EROFS";
    int mapping=drive(full,src);
    if (mapping<=0) return mapping ? errno_text(mapping) : "ENOENT";
    if (IS("ls") || IS("cat")) {
        unsigned offset;
        int ordinary = !*arg;
        if (!number(arg, &offset))
            return "EINVAL";
        return IS("ls") ? list(src, offset, ordinary, out) : read_text(src, offset, out);
    }
    if (IS("cd") || IS("mount")) {
        if (IS("mount") && !strcmp(full,"/tmp") && !strcmp(arg,"sd")) {
            int rc = tmp_mount_sd();
            return rc > 0 ? "pending: SD scan" : errno_text(rc);
        }
        if (*arg)
            return "EINVAL";
        DIR dir;
        FRESULT rc = f_opendir(&dir, src);
        if (!rc) {
            f_closedir(&dir);
            if (IS("cd"))
                strcpy(cwd[tty], full);
        }
        return fs_error(rc);
    }
    if (mount_root_path(full))
        return "EBUSY";
    if (!IS("cp") && (IS("mkdir") ? vfs_tmp_protected(full) : vfs_mutation_protected(full)))
        return "EBUSY";
    if (*src == '0' + STOCK && !IS("cp"))
        return "EROFS";
    if (copy_busy())
        return "EBUSY";
    if (IS("write"))
        return write_text(src, arg);
    if (IS("cp") || IS("mv")) {
        int persistent_sd=*src == '0'+SD && !tmp_path(full);
        char *second = word(&arg);
        if (!second || !*second || *arg || !path(tty, second, full))
            return "EINVAL";
        if (vfs_tmp_protected(full)) return "EBUSY";
        mapping=drive(full,dst);
        if (mapping<=0) return mapping ? errno_text(mapping) : "ENOENT";
        if (IS("mv") && persistent_sd && tmp_path(full)) return errno_text(-EXDEV_);
        return move_copy(src, dst, IS("mv"));
    }
    if (*arg)
        return "EINVAL";
    if (IS("touch")) {
        FILINFO info;
        FRESULT rc = f_stat(src, &info);
        if (rc == FR_NO_FILE) {
            FIL file;
            rc = f_open(&file, src, FA_CREATE_NEW | FA_WRITE);
            return fs_error(rc ? rc : f_close(&file));
        }
        if (rc)
            return fs_error(rc);
        DWORD stamp = get_fattime();
        if (!stamp)
            return "ENODATA: clock";
        info.fdate = stamp >> 16;
        info.ftime = stamp & 65535;
        return fs_error(f_utime(src, &info));
    }
    if (IS("mkdir"))
        return fs_error(f_mkdir(src));
    if (IS("rm") || IS("rmdir")) {
        FILINFO info;
        FRESULT rc = f_stat(src, &info);
        if (rc)
            return fs_error(rc);
        if ((info.fattrib & AM_DIR) && IS("rm"))
            return "EISDIR";
        if (!(info.fattrib & AM_DIR) && IS("rmdir"))
            return "ENOTDIR";
        /* FatFs also returns FR_DENIED for the FAT read-only attribute,
           independently of whether a directory contains children. */
        if (info.fattrib & AM_RDO) return "EACCES";
        rc = f_unlink(src);
        return IS("rmdir") && rc == FR_DENIED ? "ENOTEMPTY" : fs_error(rc);
    }
    return "EINVAL";
#undef IS
}

void files(enum terminal tty, const char *cmd, char *arg, char *out)
{
    fs_init();
    const char *reply = dispatch(tty, cmd, arg, out);
    if (reply) {
        if (reply != cwd[tty] &&
            (reply[0] == 'E' || !strcmp(reply, "OK") || !strcmp(reply, "queued: jobs")))
            klog(tty == TTY_LOCAL ? "fs.tty1" : "fs.pts0", cmd, reply);
        strcpy(out, reply);
        if (tty == TTY_LOCAL && !strcmp(reply, "OK")) *out = 0;
    }
}
#endif

/* ---------------- Syscall-facing VFS operations (per-process cwd) ---------------- */

static int stock_path(const char *rooted)
{
    return !strcmp(rooted, "/stock") || !strncmp(rooted, "/stock/", 7);
}

static int resolve_path(struct proc *p, const char *in, char *rooted, char *native)
{
    if (!p || !in || !*in)
        return -EINVAL_;
    char base[PATH_CAP];
    strcpy(base, p->cwd[0] ? p->cwd : "/tmp");
    if (!path_base(base, in, rooted))
        return -EINVAL_;
    if (!path_allowed(p, rooted, 1)) return -EACCES_;
    if (bin_path(rooted)) return -EROFS_;
    int rc=drive(rooted,native);
    return rc > 0 ? 0 : rc ? rc : -ENOENT_;
}

int vfs_chdir(struct proc *p, const char *path)
{
    if (!p || !path || !*path)
        return -EINVAL_;
    char rooted[PATH_CAP], native[PATH_CAP];
    const char *base = p->cwd[0] ? p->cwd : "/tmp";
    if (!path_base(base, path, rooted))
        return -EINVAL_;
    if (!path_allowed(p, rooted, 0)) return -EACCES_;
    if (!strcmp(rooted, "/") || !strcmp(rooted, "/bin")) {
        strcpy(p->cwd, rooted);
        return 0;
    }
    int mapping=drive(rooted,native);
    if (mapping<=0) return mapping ? mapping : -ENOENT_;
    fs_init();
    DIR dir;
    FRESULT rc = f_opendir(&dir, native);
    if (rc)
        return fs_errno(rc);
    f_closedir(&dir);
    if (strlen(rooted) >= sizeof p->cwd)
        return -ENAMETOOLONG_;
    strcpy(p->cwd, rooted);
    return 0;
}

int vfs_mkdir(struct proc *p, const char *path)
{
    char rooted[PATH_CAP], native[PATH_CAP];
    /* A user may create their own home, not remove/rename it or write
     * the home parent. Never trust HOME or an arbitrary caller path. */
    if (p && p->cred.uid && path && *path && vfs_canon(p->cwd,path,rooted)) {
        char own[24];
        snprintf(own,sizeof own,"/home/%u",p->cred.uid);
        if (!strcmp(own,rooted)) return sd_prepare_home(p->cred.uid);
        snprintf(own,sizeof own,"/run/user/%u",p->cred.uid);
        if (!strcmp(own,rooted)) {
            int err=run_prepare_user(0);
            if (err) return err;
            snprintf(native,sizeof native,"4:/user/%u",p->cred.uid);
            FRESULT fr=f_mkdir(native);
            return fr==FR_DENIED ? -ENOSPC_ : fs_errno(fr);
        }
    }
    int rc = resolve_path(p, path, rooted, native);
    if (rc) return rc;
    if ((mount_root_path(rooted) && !sd_root(rooted)) || vfs_tmp_protected(rooted))
        return -EBUSY_;
    if (stock_path(rooted)) return -EROFS_;
    if (copy_busy()) return -EBUSY_;
    fs_init();
    FRESULT fr=f_mkdir(native);
    if (fr==FR_DENIED && (tmp_path(rooted) || native[0]=='0'+RUN)) return -ENOSPC_;
    return fs_errno(fr);
}

int vfs_unlink(struct proc *p, const char *path, int rmdir)
{
    char rooted[PATH_CAP], native[PATH_CAP];
    int rc = resolve_path(p, path, rooted, native);
    if (rc)
        return rc;
    if (mount_root_path(rooted) || vfs_mutation_protected(rooted))
        return -EBUSY_;
    if (stock_path(rooted))
        return -EROFS_;
    if (copy_busy())
        return -EBUSY_;
    fs_init();
    FILINFO info;
    FRESULT fr = f_stat(native, &info);
    if (fr)
        return fs_errno(fr);
    int directory = (info.fattrib & AM_DIR) != 0;
    if (directory && !rmdir)
        return -EISDIR_;
    if (!directory && rmdir)
        return -ENOTDIR_;
    if (info.fattrib & AM_RDO) return -EACCES_;
    fr = f_unlink(native);
    if (rmdir && fr == FR_DENIED)
        return -ENOTEMPTY_;
    return fs_errno(fr);
}

int vfs_utime(struct proc *p, const char *path)
{
    char rooted[PATH_CAP], native[PATH_CAP];
    int rc = resolve_path(p, path, rooted, native);
    if (rc)
        return rc;
    if (mount_root_path(rooted) || vfs_mutation_protected(rooted))
        return -EBUSY_;
    if (stock_path(rooted))
        return -EROFS_;
    if (copy_busy())
        return -EBUSY_;
    fs_init();
    FILINFO info;
    FRESULT fr = f_stat(native, &info);
    if (fr == FR_NO_FILE) {
        FIL file;
        fr = f_open(&file, native, FA_CREATE_NEW | FA_WRITE);
        if (fr)
            return fs_errno(fr);
        return fs_errno(f_close(&file));
    }
    if (fr)
        return fs_errno(fr);
    DWORD stamp = get_fattime();
    if (!stamp)
        return -ENODATA_;
    info.fdate = (WORD)(stamp >> 16);
    info.ftime = (WORD)(stamp & 65535);
    return fs_errno(f_utime(native, &info));
}

int vfs_mount_path(struct proc *p, const char *path)
{
    if (path && !strcmp(path,"/")) path="/sd";
    char rooted[PATH_CAP], native[PATH_CAP];
    int rc = resolve_path(p, path, rooted, native);
    if (rc)
        return rc;
    fs_init();
    DIR dir;
    FRESULT fr = f_opendir(&dir, native);
    if (fr)
        return fs_errno(fr);
    f_closedir(&dir);
    return 0;
}

int vfs_umount(const char *path)
{
    if (!path) return -EINVAL_;
    if (!strcmp(path,"/tmp")) return tmp_umount();
    if (!strcmp(path,"/sd") || !strcmp(path,"/")) return eject_sd() ? -EBUSY_ : 0;
    return -EINVAL_;
}

/* Exact destination path only. Never overwrite or reinterpret a directory
 * as the destination parent. FAT offers no native atomic replacement. */
int vfs_rename_noreplace(struct proc *p,const char *source,const char *destination)
{
    char src[PATH_CAP],src_nat[PATH_CAP],dst[PATH_CAP],dst_nat[PATH_CAP];
    int rc=resolve_path(p,source,src,src_nat);
    if(rc)return rc;
    rc=resolve_path(p,destination,dst,dst_nat);
    if(rc)return rc;
    if(mount_root_path(src)||mount_root_path(dst)||vfs_mutation_protected(src)||vfs_mutation_protected(dst))
        return -EBUSY_;
    if(stock_path(src)||stock_path(dst))return -EROFS_;
    if(src_nat[0]!=dst_nat[0] || (src_nat[0]=='0'+SD&&!tmp_path(src)&&tmp_path(dst)))return -EXDEV_;
    if(copy_busy())return -EBUSY_;
    fs_init();
    FILINFO info;
    FRESULT fr=f_stat(src_nat,&info);
    if(fr)return fs_errno(fr);
    if(!strcmp(src_nat,dst_nat))return 0;
    if ((info.fattrib&AM_DIR) && src_nat[0]=='0'+SD && tmp_path(src)!=tmp_path(dst)) return -EXDEV_;
    if((info.fattrib&AM_DIR)&&descendant(src_nat,dst_nat))return -EINVAL_;
    fr=f_stat(dst_nat,&info);
    if(!fr)return -EEXIST_;
    if(fr!=FR_NO_FILE)return fs_errno(fr);
    return fs_errno(f_rename(src_nat,dst_nat));
}
int vfs_move(struct proc *p, const char *src_in, const char *dst_in, int move)
{
    char src[PATH_CAP], src_nat[PATH_CAP], dst[PATH_CAP], dst_nat[PATH_CAP];
    int rc = resolve_path(p, src_in, src, src_nat);
    if (rc)
        return rc;
    rc = resolve_path(p, dst_in, dst, dst_nat);
    if (rc)
        return rc;
    if (mount_root_path(src) || (move && vfs_mutation_protected(src)) || vfs_tmp_protected(dst))
        return -EBUSY_;
    if (move && src_nat[0] == '0'+SD && !tmp_path(src) && tmp_path(dst))
        return -EXDEV_; /* don't hide persistent files in a temporary session */
    if (move && stock_path(src))
        return -EROFS_;
    if (copy_busy())
        return -EBUSY_;
    fs_init();
    FILINFO info;
    FRESULT fr = f_stat(src_nat, &info);
    if (fr)
        return fs_errno(fr);
    int directory = (info.fattrib & AM_DIR) != 0;
    if (directory && move && src_nat[0]=='0'+SD && tmp_path(src)!=tmp_path(dst)) return -EXDEV_;
    if (directory && !move)
        return -EISDIR_;
    if (stock_path(dst))
        return -EROFS_;
    int dest_is_dir = mount_root_path(dst);
    if (!dest_is_dir) {
        fr = f_stat(dst_nat, &info);
        if (!fr && (info.fattrib & AM_DIR)) {
            dest_is_dir = 1;
        } else if (!fr) {
            return -EEXIST_;
        } else if (fr != FR_NO_FILE) {
            return fs_errno(fr);
        }
    }
    if (dest_is_dir) {
        const char *base = strrchr(src_nat, '/');
        base = base ? base + 1 : src_nat;
        unsigned used = (unsigned)strlen(dst_nat);
        if (used + strlen(base) + 2 > sizeof dst_nat)
            return -ENAMETOOLONG_;
        if (used && dst_nat[used - 1] != '/')
            dst_nat[used++] = '/';
        strcpy(dst_nat + used, base);
        unsigned n=strlen(dst);
        if (n+strlen(base)+2>sizeof dst) return -ENAMETOOLONG_;
        if (n && dst[n-1]!='/') dst[n++]='/';
        strcpy(dst+n,base);
        if (vfs_mutation_protected(dst)) return -EBUSY_;
        fr = f_stat(dst_nat, &info);
        if (!fr)
            return -EEXIST_;
        if (fr != FR_NO_FILE)
            return fs_errno(fr);
    }
    if (move && src_nat[0] == dst_nat[0]) {
        if (directory && descendant(src_nat, dst_nat))
            return -EINVAL_;
        return fs_errno(f_rename(src_nat, dst_nat));
    }
    if (directory || (move && src_nat[0] == '0' + SD))
        return -EXDEV_;
    rc = copy_begin(src_nat, dst_nat, move);
    if (rc == 0)
        return 1; /* queued */
    if (rc == 1)
        return 0; /* completed */
    return rc;    /* negative error or 2 = source retained */
}

int vfs_write_absolute(const char *path, const char *data)
{
    char rooted[PATH_CAP], native[PATH_CAP];
    if (!path || !data || !path_base("/", path, rooted))
        return -EINVAL_;
    int mapping=drive(rooted,native);
    if (mapping<=0) return mapping ? mapping : -ENOENT_;
    if (mount_root_path(rooted) || vfs_mutation_protected(rooted))
        return -EBUSY_;
    if (stock_path(rooted))
        return -EROFS_;
    if (copy_busy())
        return -EBUSY_;
    fs_init();
    FIL file;
    FRESULT fr = f_open(&file, native, FA_WRITE | FA_OPEN_ALWAYS);
    if (fr)
        return fs_errno(fr);
    UINT n = 0, len = (UINT)strlen(data);
    fr = f_write(&file, data, len, &n);
    if (!fr && n == len)
        fr = f_truncate(&file);
    FRESULT end = f_close(&file);
    if (fr || end)
        return fs_errno(fr ? fr : end);
    return n == len ? 0 : -ENOSPC_;
}

/* Read a nonempty, bounded file in full, rejecting truncated records. */
int fat_read_record(const char *path, void *buf, unsigned cap)
{
    FIL f;
    UINT n = 0;
    if (f_open(&f, path, FA_READ))
        return 0;
    unsigned len = f_size(&f);
    int ok = len && len <= cap && !f_read(&f, buf, len, &n) && n == len;
    return f_close(&f) || !ok ? 0 : (int)n;
}
