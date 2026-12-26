#include <stdio.h>
#include <string.h>
#include "pios/proc.h"
#include "pios/layout.h"

/* Match a complete decimal PID component, never a prefix or a FAT alias. */
struct proc *proc_path_lookup(const char *path, const char *suffix)
{
    if (strncmp(path, "/proc/", 6)) return NULL;
    path += 6;
    if (*path < '1' || *path > '9') return NULL;
    unsigned pid = 0;
    while (*path >= '0' && *path <= '9') {
        unsigned digit = *path++ - '0';
        if (pid > (INT32_MAX - digit) / 10u) return NULL;
        pid = pid * 10 + digit;
    }
    return strcmp(path, suffix) ? NULL : proc_by_pid((int)pid);
}

/* Called at open so short reads remain consistent even after process exit. */
unsigned proc_status_snapshot(const struct proc *p, char *buf, unsigned cap)
{
    unsigned rss = 0, swapped = 0;
    for (unsigned i = 0; i < p->n_pages; ++i) {
        uintptr_t pa = p->user_pages[i].pa;
        if (pa & SWAPPED) ++swapped;
        else if (pa) ++rss;
    }
    const unsigned kb = PAGE_SIZE / 1024;
    int n = snprintf(buf, cap, "Name: %s\nState: %c\nPid: %d\nPPid: %d\nUid: %u\nGid: %u\n"
                     "VmSize: %u kB\nVmRSS: %u kB\nVmSwap: %u kB\nRestricted: %u\n",
                     p->name, "?RRSZT"[p->state], p->pid, p->ppid, p->cred.uid, p->cred.gid,
                     p->n_pages * kb, rss * kb, swapped * kb, (unsigned)p->restricted);
    return n < 0 ? 0 : (unsigned)n < cap ? (unsigned)n : cap - 1;
}
