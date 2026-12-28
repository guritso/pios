/* Regular, offline partition images only. Use the target's FatFs implementation
 * including its no-replace rename, not a host library's copy/delete "move". */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "vendor/fatfs/ff.h"
#include "vendor/fatfs/diskio.h"

static int files[2] = {-1,-1}, writable[2];
static FATFS vol[2];
static uint64_t length[2];
DSTATUS disk_status(BYTE d) { return d>1 || files[d]<0 ? STA_NOINIT : 0; }
DSTATUS disk_initialize(BYTE d) { return disk_status(d); }
static int fits(BYTE d, LBA_t n, UINT count)
{
    return !disk_status(d) && count && (uint64_t)n+count<=length[d]/512;
}
DRESULT disk_read(BYTE d, BYTE *b,LBA_t n,UINT count)
{
    size_t size=(size_t)count*512;
    return fits(d,n,count) && pread(files[d],b,size,(off_t)n*512)==(ssize_t)size ? RES_OK:RES_ERROR;
}
DRESULT disk_write(BYTE d,const BYTE *b,LBA_t n,UINT count)
{
    size_t size=(size_t)count*512;
    return fits(d,n,count) && writable[d] && pwrite(files[d],b,size,(off_t)n*512)==(ssize_t)size ? RES_OK:RES_ERROR;
}
DRESULT disk_ioctl(BYTE d,BYTE op,void *buf)
{
    if (disk_status(d)) return RES_NOTRDY;
    if (op==CTRL_SYNC) return !writable[d] || !fdatasync(files[d]) ? RES_OK:RES_ERROR;
    if (op==GET_SECTOR_COUNT) { *(LBA_t *)buf=length[d]/512; return RES_OK; }
    if (op==GET_BLOCK_SIZE) { *(DWORD *)buf=1; return RES_OK; }
    return RES_PARERR;
}
DWORD get_fattime(void) { return 0; } /* never invent a wall clock */
int img_mount(unsigned d,int fd,int write)
{
    struct stat st;
    if (d>1 || files[d]>=0 || fstat(fd,&st) || !S_ISREG(st.st_mode) ||
        st.st_size<512 || st.st_size%512 || (uint64_t)st.st_size/512>UINT32_MAX) return FR_INVALID_DRIVE;
    char drive[]="0:"; drive[0]+=(char)d;
    files[d]=fd; length[d]=(uint64_t)st.st_size; writable[d]=write;
    return f_mount(&vol[d],drive,1);
}
int img_close(unsigned d)
{
    if (d>1) return FR_INVALID_DRIVE;
    char drive[]="0:"; drive[0]+=(char)d;
    FRESULT rc=f_mount(NULL,drive,0); files[d]=-1; return rc;
}
int img_kind(const char *p) /* -1 absent, -2 failure, 0 regular, 1 directory */
{
    FILINFO i; FRESULT r=f_stat(p,&i);
    if(r==FR_NO_FILE || r==FR_NO_PATH) return -1;
    return r ? -2 : !!(i.fattrib & AM_DIR);
}
long long img_size(const char *p)
{
    FILINFO info; return f_stat(p,&info) ? -1LL : (long long)info.fsize;
}
int img_read(const char *p, void *out, unsigned cap)
{
    FIL f; UINT n=0; FRESULT rc=f_open(&f,p,FA_READ);
    if(rc) return -1;
    int ok=f_size(&f)<=cap && !f_read(&f,out,(UINT)f_size(&f),&n) && n==f_size(&f);
    return f_close(&f) || !ok ? -1:(int)n;
}
int img_new(const char *p,const void *data,unsigned len)
{
    FIL f; UINT n=0; FRESULT rc=f_open(&f,p,FA_WRITE|FA_CREATE_NEW);
    if(rc) return rc;
    int ok=!f_write(&f,data,len,&n) && n==len && !f_sync(&f);
    return f_close(&f) || !ok ? FR_DISK_ERR:FR_OK;
}
int img_list(const char *p,char *buf,unsigned cap)
{
    DIR d; FILINFO i; FRESULT rc=f_opendir(&d,p);
    if(rc) return -1;
    unsigned n=0;
    while(!(rc=f_readdir(&d,&i)) && *i.fname) {
        unsigned len=(unsigned)strlen(i.fname)+1;
        if(len>cap-n){rc=FR_NOT_ENOUGH_CORE;break;}
        memcpy(buf+n,i.fname,len); n+=len;
    }
    return f_closedir(&d) || rc ? -1:(int)n;
}
