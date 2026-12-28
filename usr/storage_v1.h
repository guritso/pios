/* Copy-forward import v1 for files previously shared by the sole root login.
 * Canonical files always win, regardless of size/contents. A matching prefix
 * can resume after a reset. Never truncate an existing file; keep the source
 * readable by older packages. No heap; at most 512 bytes of streaming data. */
#pragma once
#include "dirs.h"

/* Shared-v1 personal files had no on-card UID. Import them only into the
 * numeric root account's own home, never into inherited cross-user XDG/HOME. */
static inline int sv_root_home(const char *p)
{
    const char *root="/root";
    while(*root){if(*p++!=*root++)return 0;}
    return !*p||*p=='/';
}
static inline int sv_rename(const char *a,const char *b)
{
    return (int)svc3(SYS_RENAME_NOREPLACE,(uintptr_t)a,(uintptr_t)b,0);
}
static inline int sv_write(int fd,const char *p,unsigned n)
{
    while(n){
        int r=sys_write(fd,p,n);
        if(r==-EINTR_)continue;
        if(r<=0||(unsigned)r>n)return r<0?r:-EIO_;
        p+=r;n-=(unsigned)r;
    }
    return 0;
}
static inline int sv_read(int fd,char *p,unsigned n)
{
    while(n){
        int r=sys_read(fd,p,n);
        if(r==-EINTR_)continue;
        if(r<=0||(unsigned)r>n)return r<0?r:-EIO_;
        p+=r;n-=(unsigned)r;
    }
    return 0;
}
static inline int sv_match(int src,int dst,unsigned n)
{
    char a[256],b[256];
    while(n){
        unsigned take=n<sizeof a?n:sizeof a;
        if(sv_read(src,a,take)||sv_read(dst,b,take))return -EIO_;
        for(unsigned i=0;i<take;++i)if(a[i]!=b[i])return -EEXIST_;
        n-=take;
    }
    return 0;
}
static inline int sv_absent(const char *p)
{
    int fd=sys_open(p,O_RDONLY);
    if(fd>=0){sys_close(fd);return 0;}
    return fd==-ENOENT_;
}
static inline int sv_stage(int src,int start,int size,const char *stage,const char *dest)
{
    char buf[256];
    int fd=sys_open(stage,O_RDWR|O_CREAT|O_EXCL),rc=0;
    if(fd==-EEXIST_)fd=sys_open(stage,O_RDWR);
    if(fd<0)return fd;
    int saved=sys_lseek(fd,0,SEEK_END_);
    if(saved<0)rc=saved;
    else if(saved>size)rc=-EEXIST_;
    else if(sys_lseek(src,start,SEEK_SET_)!=start||sys_lseek(fd,0,SEEK_SET_))rc=-EIO_;
    if(!rc)rc=sv_match(src,fd,(unsigned)saved);
    while(!rc&&saved<size){
        unsigned take=(unsigned)(size-saved);if(take>sizeof buf)take=sizeof buf;
        rc=sv_read(src,buf,take);
        if(!rc)rc=sv_write(fd,buf,take);
        saved+=(int)take;
    }
    if(!rc)rc=(int)svc3(SYS_FSYNC,fd,0,0);
    int closed=sys_close(fd);if(!rc)rc=closed;
    if(rc)return rc;
    fd=sys_open(stage,O_RDONLY);
    if(fd<0)return fd;
    if(sys_lseek(src,start,SEEK_SET_)!=start)rc=-EIO_;
    if(!rc)rc=sv_match(src,fd,(unsigned)size);
    char end;
    if(!rc&&(sys_read(src,&end,1)!=0||sys_read(fd,&end,1)!=0))rc=-EIO_;
    closed=sys_close(fd);if(!rc)rc=closed;
    return rc?rc:sv_rename(stage,dest);
}
/* If tail is nonzero, import only the last complete lines of an oversized
 * historical log and retain the full original. Other oversized files are
 * refused (rather than silently truncated). A partial staged file never
 * masks the original. Two reserved sidecars cap work after card failures. */
static inline int sv_import(const char *old,const char *dest,unsigned limit,int tail)
{
    if(sys_getuid()!=0)return -EACCES_;
    int dst=sys_open(dest,O_RDONLY);
    if(dst>=0){sys_close(dst);return -EEXIST_;}
    if(dst!=-ENOENT_)return dst;
    unsigned n=text_len(dest);
    char side[PROC_PATH];
    if(n+sizeof ".fhs1">sizeof side)return -ENAMETOOLONG_;
    copy_str(side,dest);copy_str(side+n,".fhs1");
    int src=sys_open(old,O_RDONLY);if(src<0)return src;
    int bytes=sys_lseek(src,0,SEEK_END_),start=0,rc=bytes<0?bytes:0;
    if(!rc&&(unsigned)bytes>limit){
        if(!tail)rc=-E2BIG_;
        else{
            start=bytes-(int)limit;
            int at=start-1;
            if(sys_lseek(src,at,SEEK_SET_)!=at)rc=-EIO_;
            start=bytes;
            char block[128];
            while(!rc&&at<bytes){
                unsigned n=(unsigned)(bytes-at);if(n>sizeof block)n=sizeof block;
                rc=sv_read(src,block,n);
                if(rc)break;
                unsigned i=0;while(i<n&&block[i]!='\n')++i;
                if(i<n){start=at+(int)i+1;break;}
                at+=(int)n;
            }
        }
    }
    if(!rc){
        rc=sv_stage(src,start,bytes-start,side,dest);
        if(rc==-EEXIST_ && sv_absent(dest)){
            side[n+4]='2';rc=sv_stage(src,start,bytes-start,side,dest);
        }
    }
    int close=sys_close(src);
    return rc?rc:close;
}
