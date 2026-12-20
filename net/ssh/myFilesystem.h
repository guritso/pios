/* wolfSSH's documented WOLFSSH_USER_FILESYSTEM port entry point. */
#pragma once
#include <stddef.h>
#include <time.h>
#ifdef PIOS_SFTP_ERRNO
#include <errno.h>
#include "pios/proc.h"
#define EPERM EPERM_
#define ENOTDIR ENOTDIR_
#define EACCES EACCES_
#define EEXIST EEXIST_
#define EIO EIO_
#define EBADF EBADF_
#define ENOMEM ENOMEM_
#define EISDIR EISDIR_
#define ENAMETOOLONG ENAMETOOLONG_
#define EFBIG 27
/* The tiny ARM libc supplies time_t but no broken-down calendar. */
struct tm { int tm_sec,tm_min,tm_hour,tm_mday,tm_mon,tm_year,tm_wday,tm_yday,tm_isdst; };
struct tm *pios_sftp_gmtime(const time_t *,struct tm *);
#define localtime_r pios_sftp_gmtime
/* The cooperative filesystem callback and wolfSSH consume this value in
 * the same poll turn. No unrelated libc or crypto code is redirected. */
extern int pios_sftp_errno;
#undef errno
#define errno pios_sftp_errno
#define WOLFSSH_SFTP_ERRNO
#endif
struct WOLFSSH;
struct WS_SFTP_FILEATRB;
struct proc;
struct pios_sftp_dir;
struct dirent { char d_name[256]; };
struct proc *sftp_files_new(void);
void sftp_files_free(struct proc *);
int sftp_open(void *, const char *, int);
int sftp_close(void *, int);
int sftp_read(void *, int, unsigned char *, unsigned, const unsigned *);
int sftp_write(void *, int, const unsigned char *, unsigned, const unsigned *);
int sftp_opendir(void *, struct pios_sftp_dir **, const char *);
struct dirent *sftp_readdir(void *, struct pios_sftp_dir **);
int sftp_closedir(void *, struct pios_sftp_dir **);
char *sftp_cwd(char *, unsigned);
int SFTP_GetAttributes(void *, const char *, struct WS_SFTP_FILEATRB *, unsigned char, void *);
int SFTP_GetAttributes_Handle(struct WOLFSSH *, int, char *, struct WS_SFTP_FILEATRB *);
#define WS_DELIM '/'
#define WOLFSSH_O_RDONLY 0
#define WOLFSSH_O_WRONLY 1
#define WOLFSSH_O_RDWR 2
#define WOLFSSH_O_CREAT 4
#define WOLFSSH_O_TRUNC 8
#define WOLFSSH_O_APPEND 16
#define WOLFSSH_O_EXCL 32
#define WFD int
#define WFILE int
#define WDIR struct pios_sftp_dir *
#define WGETCWD(fs,buf,n) sftp_cwd((buf),(n))
#define WOPEN(fs,p,m,perm) sftp_open((fs),(p),(m))
#define WCLOSE(fs,fd) sftp_close((fs),(fd))
#define WPREAD(fs,fd,b,n,o) sftp_read((fs),(fd),(b),(n),(o))
#define WPWRITE(fs,fd,b,n,o) sftp_write((fs),(fd),(b),(n),(o))
#define WOPENDIR(fs,h,d,p) sftp_opendir((fs),(d),(p))
#define WREADDIR(fs,d) sftp_readdir((fs),(d))
#define WCLOSEDIR(fs,d) sftp_closedir((fs),(d))
/* The server does not export permission changes, deletion or renames. */
#define WMKDIR(fs,p,m) (-1)
#define WRMDIR(fs,p) (-1)
#define WREMOVE(fs,p) (-1)
#define WRENAME(fs,p,n) (-1)
#define WCHMOD(fs,p,m) (-1)
#define WFCHMOD(fs,fd,m) (-1)
/* Upstream shares client cleanup with its server; no client files exist. */
#define WFCLOSE(fs,f) ((f) != NULL ? sftp_close((fs),*(f)) : -1)
#define WFOPEN(fs,f,n,m) (-1)
#define WFREAD(fs,b,s,n,f) (-1)
#define WFWRITE(fs,b,s,n,f) (-1)
#define WFSEEK(fs,f,o,w) (-1)
#define WSEEK_SET 0
#define WSEEK_END 2
#define WBADFILE (-1)
