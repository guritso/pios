#include <string.h>
#include "pios/proc.h"

/* The root-created directory is the ownership boundary, like a separate
 * FAT mount with fixed uid/gid and mask. Never grant a write on its parent. */
static unsigned area(const char *path, unsigned *id, int *inside)
{
    if (strncmp(path, "/tmp/", 5) || (path[5] != 'u' && path[5] != 'g') ||
        path[6] != '/' || path[7] < '1' || path[7] > '9') return 0;
    unsigned n = 0;
    const char *s = path + 7;
    while (*s >= '0' && *s <= '9') {
        unsigned digit = *s++ - '0';
        if (n > (INT32_MAX - digit) / 10u) return 0;
        n = n * 10 + digit;
    }
    if (*s && *s != '/') return 0;
    *id = n;
    *inside = *s == '/';
    return path[5] == 'u' ? 0700 : 0770;
}

unsigned fat_permissions(const char *path)
{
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
    return !strcmp(path, "/") || !strcmp(path, "/bin") ||
           !strncmp(path, "/bin/", 5) || !strcmp(path, "/proc") ||
           !strcmp(path, "/proc/version") || !strcmp(path, "/proc/uptime") ||
           !strcmp(path, "/proc/meminfo") || proc_path_lookup(path, "") ||
           proc_path_lookup(path, "/status");
}
