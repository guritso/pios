#include <string.h>
#include "pios/proc.h"

/* Check canonical paths before translating them into FAT drive names.
 * No spelling of a physical mount is public, including its 8.3 aliases. */
int path_allowed(const struct proc *p, const char *path, int write)
{
    if (!p || !p->cred.uid || !strcmp(path, "/dev/null")) return 1;
    if (write) return 0;
    return !strcmp(path, "/") || !strcmp(path, "/bin") ||
           !strncmp(path, "/bin/", 5) || !strcmp(path, "/proc") ||
           !strcmp(path, "/proc/version") || !strcmp(path, "/proc/uptime") ||
           !strcmp(path, "/proc/meminfo") || proc_path_lookup(path, "") ||
           proc_path_lookup(path, "/status");
}
