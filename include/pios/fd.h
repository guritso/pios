#pragma once
#include <stdint.h>
#include "pios/proc.h"
#include "pios/stat.h"

void fd_stdio(struct proc *p, int tty);
int fd_dup(struct proc *, int, int);
int fd_inherit(struct proc *dst, const struct proc *src);
int fd_fork(struct proc *dst, const struct proc *src);
int fd_fcntl(struct proc *, int, unsigned, unsigned);
int fd_fstat(struct proc *, int, struct pios_stat *);
int fd_stat(struct proc *, const char *, struct pios_stat *);
int fd_access(struct proc *, const char *, unsigned);
int fd_readdir(struct proc *,int,struct pios_dirent *);
int fd_volume_busy(unsigned drive);
void fd_close_all(struct proc *p);
int fd_close(struct proc *p, int fd);
int fd_open(struct proc *p, const char *path, int flags);
long fd_read(struct proc *p, int fd, void *buf, uint32_t len);
long fd_write(struct proc *p, int fd, const void *buf, uint32_t len);
long fd_lseek(struct proc *p, int fd, int32_t offset, int whence);
int fd_fsync(struct proc *, int);
int fd_ftruncate(struct proc *, int, int32_t);
int fd_regular_size(struct proc *p, int fd, uint32_t *size);
int fd_getdents(struct proc *p, int fd, char *name, uint32_t cap, int exact);
int fd_pipe(struct proc *p, int out[2]);
int vfs_canon(const char *base, const char *in, char *rooted);
int vfs_tmp_protected(const char *rooted);
int vfs_mutation_protected(const char *rooted);
int vfs_chdir(struct proc *p, const char *path);
int vfs_mkdir(struct proc *p, const char *path);
int vfs_unlink(struct proc *p, const char *path, int rmdir);
int vfs_utime(struct proc *p, const char *path);
int vfs_mount_path(struct proc *p, const char *path);
int vfs_umount(const char *path);
int vfs_rename_noreplace(struct proc *, const char *, const char *);
int vfs_move(struct proc *p, const char *src, const char *dst, int move);
int vfs_write_absolute(const char *path, const char *data);

int fd_pipe_stdio(struct proc *, int, struct pfd *);
long pipe_end_read(struct pfd *, void *, uint32_t);
long pipe_end_write(struct pfd *, const void *, uint32_t);
void pipe_end_close(struct pfd *);
