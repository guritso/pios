#pragma once
#include <stdint.h>
#include "pios/proc.h"

void fd_stdio(struct proc *p, int tty);
int fd_dup(struct proc *, int, int);
int fd_inherit(struct proc *dst, const struct proc *src);
int fd_volume_busy(unsigned drive);
void fd_close_all(struct proc *p);
int fd_close(struct proc *p, int fd);
int fd_open(struct proc *p, const char *path, int flags);
long fd_read(struct proc *p, int fd, void *buf, uint32_t len);
long fd_write(struct proc *p, int fd, const void *buf, uint32_t len);
long fd_lseek(struct proc *p, int fd, int32_t offset, int whence);
int fd_getdents(struct proc *p, int fd, char *name, uint32_t cap);
int fd_pipe(struct proc *p, int out[2]);
int vfs_canon(const char *base, const char *in, char *rooted);
int vfs_tmp_protected(const char *rooted);
int vfs_chdir(struct proc *p, const char *path);
int vfs_mkdir(struct proc *p, const char *path);
int vfs_unlink(struct proc *p, const char *path, int rmdir);
int vfs_utime(struct proc *p, const char *path);
int vfs_mount_path(struct proc *p, const char *path);
int vfs_umount(const char *path);
int vfs_move(struct proc *p, const char *src, const char *dst, int move);
int vfs_write_absolute(const char *path, const char *data);
