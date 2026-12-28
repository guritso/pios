#pragma once
#include "pios/pkg_config.h"

static int pkg_conf_present(const char *path)
{
    int fd=sys_open(path,O_RDONLY);
    if (fd==-ENOENT_) return 0;
    if (fd<0) return fd;
    char c; int rc=sys_read(fd,&c,1),close=sys_close(fd);
    return rc<0?rc:close?close:1;
}

static int pkg_conf_dir(const char *path)
{
    int rc=sys_mkdir(path);
    return rc==-EEXIST_?0:rc;
}

static int pkg_conf_match(const char *path,const char *expected,unsigned len)
{
    char copy[160];
    int f=sys_open(path,O_RDONLY);
    if (f<0) return f;
    int n=sys_read(f,copy,sizeof copy),end=sys_close(f);
    if (n<0 || end) return n<0?n:end;
    if ((unsigned)n!=len) return -EIO_;
    for (unsigned i=0;i<len;i++) if (copy[i]!=expected[i]) return -EIO_;
    return 0;
}

/* Use one file-locking FAT handle across both no-replace renames. On a
 * failed or torn update the old value remains live or in "previous"; the
 * next explicit set recovers it. Never write a fallback at the card root. */
static int pkg_conf_set(const char *url)
{
    char line[160];
    unsigned n=text_len(url);
    if (!pkg_after_prefix(url,"http://") || n<=7 || n+6>sizeof line) return -EINVAL_;
    for (unsigned i=0;i<n;i++)
        if ((unsigned char)url[i]<=32 || (unsigned char)url[i]>126) return -EINVAL_;
    copy_str(line,"url="); copy_str(line+4,url);
    unsigned len=n+5; line[len-1]='\n'; line[len]=0;
    /* /etc is a protected VFS mount point; its physical backing directory
     * can be absent on a fresh card. There is still just one config file. */
    int rc=pkg_conf_dir("/sd/etc");
    if (!rc) rc=pkg_conf_dir("/etc/pios");
    if (!rc) rc=pkg_conf_dir(PIOS_PKG_TXN);
    if (rc) return rc;
    const char *lockpath=PIOS_PKG_TXN "/writer", *stage=PIOS_PKG_TXN "/next";
    /* A valid, zero-length writer inode owns this bounded scratch area.
     * Don't adopt names left in an unrelated pre-existing directory. */
    int lock=sys_open(lockpath,O_RDWR);
    if (lock==-ENOENT_) {
        int st=pkg_conf_present(stage), prev=pkg_conf_present(PIOS_PKG_PREV);
        if(st || prev) return st<0?st:prev<0?prev:-EEXIST_;
        lock=sys_open(lockpath,O_RDWR|O_CREAT|O_EXCL);
    }
    if (lock<0) return lock;
    char guard;
    int g=sys_read(lock,&guard,1);
    if (g) { rc=g<0?g:-EEXIST_; goto end; }
    int old=pkg_conf_present(PIOS_PKG_CONF), bak=pkg_conf_present(PIOS_PKG_PREV);
    if (old<0 || bak<0) { rc=old<0?old:bak; goto end; }
    if (!old && bak) {
        rc=sys_move(PIOS_PKG_PREV,PIOS_PKG_CONF,1);
        if (rc) goto end;
        old=1;bak=0;
    }
    rc=sys_unlink(stage);
    if (rc && rc!=-ENOENT_) goto end;
    int fd=sys_open(stage,O_WRONLY|O_CREAT|O_EXCL);
    if (fd<0) { rc=fd;goto end; }
    int wrote=sys_write(fd,line,len), close=sys_close(fd);
    if (wrote!=(int)len || close) { rc=wrote<0?wrote:close?close:-ENOSPC_;goto end; }
    rc=pkg_conf_match(stage,line,len);
    if (rc) goto end;
    if (bak && (rc=sys_unlink(PIOS_PKG_PREV))) goto end;
    if (old && (rc=sys_move(PIOS_PKG_CONF,PIOS_PKG_PREV,1))) goto end;
    rc=sys_move(stage,PIOS_PKG_CONF,1);
    if (rc) {
        if (old) (void)sys_move(PIOS_PKG_PREV,PIOS_PKG_CONF,1);
        goto end;
    }
    rc=pkg_conf_match(PIOS_PKG_CONF,line,len);
    if (!rc && old) rc=sys_unlink(PIOS_PKG_PREV);
end:
    { int out=sys_close(lock); return rc?rc:out; }
}
