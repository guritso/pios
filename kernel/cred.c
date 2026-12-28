#include "pios/proc.h"
#include "pios/storage.h"

/* No set-ID executable bits or supplementary groups. All three identities
 * change together. A non-root process cannot restore an earlier identity. */
int cred_call(struct proc *p, unsigned nr, unsigned id)
{
    switch (nr) {
    case SYS_GETUID: case SYS_GETEUID: return p->cred.uid;
    case SYS_GETGID: case SYS_GETEGID: return p->cred.gid;
    case SYS_SETUID: case SYS_SETGID: {
        if (id > INT32_MAX) return -EINVAL_;
        unsigned *slot = nr == SYS_SETUID ? &p->cred.uid : &p->cred.gid;
        if (p->cred.uid && id != *slot) return -EPERM_;
        unsigned old=*slot;
        *slot = id;
        /* A full /run must never keep a caller privileged. The private
         * directory is best-effort and can be retried by its own UID. */
        if (nr == SYS_SETUID && id && id != old) (void)run_prepare_user(id);
        return 0;
    }
    default: return -ENOSYS_;
    }
}

/* User requests only. Kernel terminal teardown and signal delivery retain
 * their own authority. New services are privileged until reviewed. */
int user_call_allowed(unsigned nr)
{
    switch (nr) {
    case SYS_EXIT: case SYS_YIELD: case SYS_GETPID: case SYS_GETPPID:
    case SYS_GETPGRP: case SYS_SETPGID: case SYS_TIMES: case SYS_SLEEP_MS:
    case SYS_SIGACTION: case SYS_SIGRETURN: case SYS_SIGMASK:
    case SYS_SIGACTION_POSIX: case SYS_SIGSUSPEND: case SYS_KILL: case SYS_KILL_POSIX:
    case SYS_FORK: case SYS_SPAWN: case SYS_SPAWNVE: case SYS_SPAWNVE_ATTR:
    case SYS_EXEC: case SYS_EXECVE: case SYS_WAIT: case SYS_WAITPID: case SYS_WAITPOSIX:
    case SYS_ALLOC_PAGE: case SYS_GETCWD: case SYS_CHDIR:
    case SYS_OPEN: case SYS_STAT: case SYS_ACCESS: case SYS_FSTAT:
    case SYS_CLOSE: case SYS_READ: case SYS_WRITE: case SYS_LSEEK:
    case SYS_GETDENTS: case SYS_GETDENTS_FULL: case SYS_READDIR:
    case SYS_PIPE: case SYS_PIPE2: case SYS_DUP: case SYS_FCNTL:
    case SYS_FDTYPE: case SYS_ISATTY: case SYS_TTY: case SYS_FSYNC:
    case SYS_FTRUNCATE: case SYS_MKDIR: case SYS_RMDIR: case SYS_UNLINK:
    case SYS_UTIME: case SYS_RENAME_NOREPLACE: case SYS_MOVE:
        return 1;
    default: return 0;
    }
}
