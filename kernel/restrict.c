#include "pios/proc.h"

/* Descriptor-only execution. New syscalls require explicit review here.
 * No open, ioctl, descriptor duplication, process creation or replacement. */
int restricted_call_allowed(const struct trapframe *tf)
{
    switch (tf->r[7]) {
    case SYS_EXIT:
    case SYS_YIELD:
    case SYS_GETPID:
    case SYS_GETPPID:
    case SYS_SLEEP_MS:
    case SYS_TIMES:
    case SYS_ALLOC_PAGE:
    case SYS_SIGACTION:
    case SYS_SIGACTION_POSIX:
    case SYS_SIGMASK:
    case SYS_SIGRETURN:
        return 1;
    case SYS_READ:
        return tf->r[0] == 0;
    case SYS_WRITE:
        return tf->r[0] == 1 || tf->r[0] == 2;
    case SYS_CLOSE:
    case SYS_FDTYPE:
    case SYS_ISATTY:
        return tf->r[0] < 3;
    default:
        return 0;
    }
}
