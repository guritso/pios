#include "pios/proc.h"

/* Only resident user mappings and the L2 page become available immediately.
 * Stacks survive until wait, and SD swap slots cannot satisfy a page fault.
 * Never let an unprivileged allocator select another user's victim. */
unsigned oom_releasable(const struct proc *p, const struct proc *requester)
{
    if (p->pid <= 1 || p->is_shell || p->state == PROC_UNUSED ||
        p->state == PROC_ZOMBIE || p->waiting_pid > 0 ||
        (requester->cred.uid && requester->cred.uid != p->cred.uid))
        return 0;
    unsigned pages = !!p->l2_table;
    for (unsigned i = 0; i < p->n_pages; ++i) {
        uintptr_t pa = p->user_pages[i].pa;
        if (pa && !(pa & SWAPPED)) ++pages;
    }
    return pages;
}
