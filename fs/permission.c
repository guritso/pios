#include <string.h>
#include "pios/proc.h"

/* The root-created directory is the ownership boundary, like a separate
 * FAT mount with fixed uid/gid and mask. Never grant a write on its parent. */
static unsigned area(const char *path, unsigned *id, int *inside)
{
    const char *s;
    unsigned mask=0700;
    if (!strncmp(path,"/home/",6)) s=path+6;
    else if (!strncmp(path,"/run/user/",10)) s=path+10;
    else if (!strncmp(path,"/tmp/u/",7) || !strncmp(path,"/tmp/g/",7)) {
        mask=path[5]=='g' ? 0770 : 0700;
        s=path+7;
    } else return 0;
    /* UID 0 uses /root. Leading zeros and FAT short/long alias spellings
     * never confer another process's ownership boundary. */
    if (*s<'1' || *s>'9') return 0;
    unsigned n = 0;
    while (*s >= '0' && *s <= '9') {
        unsigned digit = *s++ - '0';
        if (n > (INT32_MAX - digit) / 10u) return 0;
        n = n * 10 + digit;
    }
    if (*s && *s != '/') return 0;
    *id = n;
    *inside = *s == '/';
    return mask;
}

static int public_resources(const char *path)
{
    return !strcmp(path,"/usr") || !strcmp(path,"/usr/share") ||
           !strncmp(path,"/usr/share/",11) || !strcmp(path,"/usr/lib") ||
           !strncmp(path,"/usr/lib/",9);
}

unsigned fat_permissions(const char *path)
{
    if (public_resources(path)) return 0555;
    unsigned id;
    int inside;
    unsigned mask = area(path, &id, &inside);
    return mask ? mask : 0700;
}

/* Check canonical paths before translating them into FAT drive names.
 * No spelling of a physical mount is public, including its 8.3 aliases. */
int path_allowed(const struct proc *p, const char *path, int write)
{
    if (!p || !p->cred.uid || !strcmp(path, "/dev/null")) return 1;
    unsigned id;
    int inside;
    unsigned mask = area(path, &id, &inside);
    if (mask) {
        if (write && !inside) return 0;
        return id == (mask == 0700 ? p->cred.uid : p->cred.gid);
    }
    if (write) return 0;
    return public_resources(path) || !strcmp(path,"/home") || !strcmp(path,"/run") || !strcmp(path,"/run/user") ||
           !strcmp(path, "/") || !strcmp(path, "/bin") ||
           !strncmp(path, "/bin/", 5) || !strcmp(path, "/proc") ||
           !strcmp(path, "/proc/version") || !strcmp(path, "/proc/uptime") ||
           !strcmp(path, "/proc/meminfo") || proc_path_lookup(path, "") ||
           proc_path_lookup(path, "/status");
}
