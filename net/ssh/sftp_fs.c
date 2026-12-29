/* SFTP v3 packet framing/handles come from wolfSSH. This adapter owns just
 * the per-session PiOS descriptors and the exported microSD namespace. */
#include "pios/memory.h"
#include <wolfssh/wolfsftp.h>
#include "pios/fd.h"
#include "pios/storage.h"
#include "pios/swap.h"
#include <stdlib.h>
#include <string.h>

_Static_assert(WOLFSSH_O_RDONLY == O_RDONLY && WOLFSSH_O_WRONLY == O_WRONLY &&
               WOLFSSH_O_RDWR == O_RDWR && WOLFSSH_O_CREAT == O_CREAT &&
               WOLFSSH_O_TRUNC == O_TRUNC && WOLFSSH_O_EXCL == O_EXCL &&
               WOLFSSH_O_APPEND == O_APPEND, "SFTP and VFS open flags must match");
int pios_sftp_errno;
/* The freestanding ARM libc lacks the reentrant POSIX tokenizer used by
 * wolfSSH_RealPath. Keep its cursor owned by the caller. */
char *strtok_r(char *s,const char *delim,char **save)
{
    if (!s) s=*save;
    if (!s) return NULL;
    while (*s && strchr(delim,*s)) ++s;
    if (!*s) { *save=s; return NULL; }
    char *start=s;
    while (*s && !strchr(delim,*s)) ++s;
    if (*s) *s++=0;
    *save=s;
    return start;
}
struct pios_sftp_dir {
    int fd;
    char path[PATH_CAP];
    struct dirent current;
};

struct proc *sftp_files_new(void) { return kcalloc(MEM_SSH, 1,sizeof(struct proc)); }
void sftp_files_free(struct proc *p)
{
    if (p) {
        fd_close_all(p);
        free(p);
    }
}

static int fail(int e) { errno = e; return -1; }
static int result(int rc) { return rc < 0 ? fail(-rc) : rc; }
static const unsigned char days_in_month[]={31,28,31,30,31,30,31,31,30,31,30,31};
static unsigned leap(unsigned y) { return !(y%4) && (y%100 || !(y%400)); }
struct tm *pios_sftp_gmtime(const time_t *t,struct tm *out)
{
    uint32_t sec=(uint32_t)*t, days=sec/86400u;
    unsigned y=1970,m=0;
    while (days>=365+leap(y)) { days-=365+leap(y); ++y; }
    while (m<11 && days>=days_in_month[m]+(m==1 && leap(y))) {
        days-=days_in_month[m]+(m==1 && leap(y)); ++m;
    }
    *out=(struct tm){.tm_year=(int)y-1900,.tm_mon=(int)m,.tm_mday=(int)days+1,
                     .tm_hour=(int)(sec/3600%24),.tm_min=(int)(sec/60%60),.tm_sec=(int)(sec%60)};
    return out;
}
static uint32_t fat_time(unsigned d,unsigned t)
{
    unsigned y=1980+(d>>9),m=(d>>5)&15,day=d&31,h=t>>11,min=(t>>5)&63,s=(t&31)*2;
    if (!m || m>12 || !day || day>days_in_month[m-1]+(m==2 && leap(y)) ||
        h>23 || min>59 || s>59) return 0;
    unsigned days=0;
    for (unsigned i=1970;i<y;i++) days+=365+leap(i);
    for (unsigned i=1;i<m;i++) days+=days_in_month[i-1]+(i==2 && leap(y));
    uint64_t result=((uint64_t)days+day-1)*86400+h*3600+min*60+s;
    return result<=UINT32_MAX ? (uint32_t)result : 0;
}
char *sftp_cwd(char *out, unsigned n)
{
    if (!out || n < sizeof("/sd")) return NULL;
    memcpy(out,"/sd",sizeof("/sd"));
    return out;
}
static int suffix(const char *s, const char *end)
{
    size_t n = strlen(s), m = strlen(end);
    return n >= m && !strcasecmp(s+n-m,end);
}
/* Protect exact private root entries in the limited transfer profile,
 * independently of the caller being root or the swap file being active.
 * Historical Rin state is not a public export just because older releases
 * stored it directly at the physical root. Do not ban unrelated file prefixes. */
static int private_name(const char *s, int top)
{
    return !*s || s[0] == '.' || s[0] == ' ' || suffix(s,".part") ||
           suffix(s,".swp") || !strcasecmp(s,"swapfile") ||
           (top && (!strcasecmp(s,"etc") || !strcasecmp(s,"root") || !strcasecmp(s,"home") ||
                    !strcasecmp(s,"swap") ||
                    !strcasecmp(s,"usr") || !strcasecmp(s,"var") || !strcasecmp(s,"boot") ||
                    !strcasecmp(s,"tmp") || !strcasecmp(s,"PIOS-TMP") || !strcasecmp(s,"PKG.CONF") ||
                    !strcasecmp(s,"REPO.URL") || !strcasecmp(s,"System Volume Information") ||
                    !strcasecmp(s,"rin-ctr.txt") || !strcasecmp(s,"rin-ctr2.txt") ||
                    !strcasecmp(s,"rinout0.bin") || !strcasecmp(s,"rinout1.bin") ||
                    !strcasecmp(s,"rinrecv.bin") || !strcasecmp(s,"rinmsg.lck") ||
                    !strcasecmp(s,"rin-in.txt") || !strcasecmp(s,"rin-out.txt") ||
                    !strcasecmp(s,"rin-net.txt") || !strcasecmp(s,"rin-service.log")));
}

/* FatFs has no symlinks. Still walk each component and compare its actual
 * long name: FAT drive prefixes, case, and 8.3 aliases must not grant an
 * alternate route to configuration, credentials, tmp sessions, or swap. */
static int inspect(const char *path, int allow_new, char *rooted, FILINFO *info)
{
    if (!path || !vfs_canon("/sd",path,rooted) || strncmp(rooted,"/sd",3) ||
        (rooted[3] && rooted[3] != '/')) return fail(EACCES);
    if (!rooted[3]) {
        memset(info,0,sizeof *info);
        info->fattrib=AM_DIR;
        return 0;
    }
    const char *active_swap=swap_sd_path();
    if (active_swap && !strcasecmp(rooted,active_swap)) return fail(EACCES);
    fs_init();
    char native[PATH_CAP]="1:";
    unsigned end=2;
    const char *name=rooted+4;
    int top=1;
    while (*name) {
        const char *slash=strchr(name,'/');
        unsigned n=slash ? (unsigned)(slash-name) : (unsigned)strlen(name);
        if (!n || end+1+n >= sizeof native) return fail(ENAMETOOLONG);
        native[end++]='/';
        char *part=native+end;
        memcpy(part,name,n);
        part[n]=0;
        end+=n;
        if (private_name(part,top)) return fail(EACCES);
        FRESULT fr=f_stat(native,info);
        if (fr) {
            if (!slash && allow_new && fr==FR_NO_FILE) return 1;
            return fail(-fs_errno(fr));
        }
        if (strcasecmp(part,info->fname) || private_name(info->fname,top) ||
            (info->fattrib & (AM_HID|AM_SYS))) return fail(EACCES);
        if (!slash) return 0;
        if (!(info->fattrib & AM_DIR)) return fail(ENOTDIR);
        top=0; name=slash+1;
    }
    return fail(EINVAL);
}
int sftp_open(void *fs,const char *path,int flags)
{
    FILINFO st;
    char rooted[PATH_CAP];
    if (!fs) return fail(EACCES);
    int writing=(flags&O_ACCMODE)!=O_RDONLY;
    int newfile=inspect(path,writing && (flags&O_CREAT),rooted,&st);
    if (newfile<0) return -1;
    if (!newfile && (st.fattrib&AM_DIR)) return fail(EISDIR);
    if (writing) {
        /* No replacement/truncation of existing files, even by default scp.
         * New uploads use the normal PiOS exclusive-create + volume locks. */
        if (!newfile || !(flags&O_CREAT)) return fail(EACCES);
        int health=sd_health("sftp");
        if (health<0) return result(health);
        flags|=O_EXCL;
    } else if (flags!=O_RDONLY) return fail(EACCES);
    return result(fd_open(fs,rooted,flags));
}
int sftp_close(void *fs,int fd) { return result(fd_close(fs,fd)); }
static int at(void *fs,int fd,const unsigned *off,int writing)
{
    uint32_t size;
    if (fd_regular_size(fs,fd,&size)<0) return fail(EBADF);
    if (off[1] || off[0] > size) return writing ? fail(EINVAL) : 0;
    if (off[0]>0x7fffffffU) return fail(EFBIG);
    if (fd_lseek(fs,fd,(int32_t)off[0],SEEK_SET_)<0) return fail(EIO);
    return 1;
}
int sftp_read(void *fs,int fd,unsigned char *buf,unsigned n,const unsigned *off)
{
    int rc=at(fs,fd,off,0);
    return rc<=0 ? rc : result(fd_read(fs,fd,buf,n));
}
int sftp_write(void *fs,int fd,const unsigned char *buf,unsigned n,const unsigned *off)
{
    int rc=at(fs,fd,off,1);
    if (rc<=0) return rc;
    long wrote=fd_write(fs,fd,buf,n);
    return wrote<0 ? result(wrote) : ((unsigned)wrote==n ? (int)n : fail(ENOSPC_));
}
int sftp_opendir(void *fs,struct pios_sftp_dir **out,const char *path)
{
    FILINFO st;
    char rooted[PATH_CAP];
    if (!fs || inspect(path,0,rooted,&st)<0) return -1;
    if (!(st.fattrib&AM_DIR)) return fail(ENOTDIR);
    struct pios_sftp_dir *d=kcalloc(MEM_SSH, 1,sizeof *d);
    if (!d) return fail(ENOMEM);
    d->fd=fd_open(fs,rooted,O_RDONLY|O_DIRECTORY);
    if (d->fd<0) { int rc=d->fd; free(d); return result(rc); }
    strcpy(d->path,rooted); *out=d;
    return 0;
}
struct dirent *sftp_readdir(void *fs, struct pios_sftp_dir **dir)
{
    struct pios_sftp_dir *d=*dir;
    for (;;) {
        int rc=fd_getdents(fs,d->fd,d->current.d_name,sizeof d->current.d_name,1);
        if (rc<=0) { errno=-rc; return NULL; }
        const char *s=d->current.d_name;
        if (private_name(s,!strcmp(d->path,"/sd"))) continue;
        char path[PATH_CAP],rooted[PATH_CAP]; FILINFO st;
        size_t a=strlen(d->path),b=strlen(s);
        if (a+1+b>=sizeof path) continue;
        memcpy(path,d->path,a); path[a]='/'; memcpy(path+a+1,s,b+1);
        if (inspect(path,0,rooted,&st)==0) return &d->current;
        if (errno!=EACCES && errno!=ENOENT) return NULL;
    }
}
int sftp_closedir(void *fs,struct pios_sftp_dir **d)
{
    if (!d || !*d) return fail(EBADF);
    int rc=fd_close(fs,(*d)->fd);
    free(*d); *d=NULL;
    return result(rc);
}
static void attr(WS_SFTP_FILEATRB *a,unsigned size,int dir)
{
    memset(a,0,sizeof *a);
    a->flags=WOLFSSH_FILEATRB_SIZE|WOLFSSH_FILEATRB_PERM;
    a->sz[0]=size;
    a->per=dir ? 0040755 : 0100444;
}
int SFTP_GetAttributes(void *fs,const char *path,WS_SFTP_FILEATRB *a,
                       unsigned char nofollow,void *heap)
{
    (void)nofollow; (void)heap;
    char rooted[PATH_CAP]; FILINFO info;
    if (!fs || inspect(path,0,rooted,&info)<0) return WS_BAD_FILE_E;
    attr(a,info.fsize,!!(info.fattrib & AM_DIR));
    /* FAT carries local wall time only. Preserve its civil timestamp; an
     * unsynchronized zero date has no time attribute. */
    uint32_t t=fat_time(info.fdate,info.ftime);
    if (t) { a->flags|=WOLFSSH_FILEATRB_TIME; a->mtime=a->atime=t; }
    return WS_SUCCESS;
}
int SFTP_GetAttributes_Handle(WOLFSSH *ssh,int fd,char *name,WS_SFTP_FILEATRB *a)
{
    (void)name;
    uint32_t size;
    if (fd_regular_size(wolfSSH_GetFilesystemHandle(ssh),fd,&size)<0) return WS_BAD_FILE_E;
    attr(a,size,0);
    return WS_SUCCESS;
}
