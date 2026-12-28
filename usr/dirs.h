#pragma once
/* PiOS process paths. Resolve without I/O; create only on first write.
 * An empty/missing app argument means the base itself. Return negative errno. */
#include "env.h"
#include "pios/account.h"

enum pios_scope {
    PIOS_HOME, PIOS_CONFIG, PIOS_CACHE, PIOS_STATE, PIOS_DATA, PIOS_RUNTIME,
    PIOS_SYSCONFIG, PIOS_SYSSTATE, PIOS_SYSCACHE, PIOS_SYSLOG, PIOS_SYSRUN,
    PIOS_TMP, PIOS_DOWNLOADS, PIOS_PICTURES
};

static inline int pios_component_n(const char *s,unsigned n)
{
    if (!s || !n || (n==1 && *s=='.') || (n==2 && s[0]=='.' && s[1]=='.') ||
        s[n-1]=='.' || s[n-1]==' ') return 0;
    for (unsigned i=0;i<n;i++) {
        unsigned c=(unsigned char)s[i];
        if (c<32 || c==127 || c=='/' || c=='\\' || c==':' || c=='"' ||
            c=='*' || c=='?' || c=='<' || c=='>' || c=='|') return 0;
    }
    return 1;
}

static inline int pios_absolute(const char *path)
{
    if (!path || *path!='/') return 0;
    const char *p=path+1;
    if (!*p) return 1;
    for (;;) {
        const char *end=p;
        while (*end && *end!='/') ++end;
        if (!pios_component_n(p,(unsigned)(end-p))) return 0;
        if (!*end) return (unsigned)(end-path)<PROC_PATH;
        p=end+1;
    }
}

/* out may be the same buffer as base. One component only; never normalizes
 * unexpected separators or accepts FAT drive syntax, aliases '.' or '..'. */
static inline int pios_path(char *out,unsigned cap,const char *base,const char *leaf)
{
    if (!out || !cap || !pios_absolute(base) || !leaf) return -EINVAL_;
    unsigned a=text_len(base), b=text_len(leaf), slash=a!=1;
    if (!pios_component_n(leaf,b)) return -EINVAL_;
    if (a+slash+b>=cap || a+slash+b>=PROC_PATH) return -ENAMETOOLONG_;
    if (base!=out) for (unsigned i=0;i<a;i++) out[i]=base[i];
    if (slash) out[a++]='/';
    for (unsigned i=0;i<=b;i++) out[a+i]=leaf[i];
    return 0;
}

static inline int pios_copy_dir(char *out,unsigned cap,const char *base)
{
    if (!out || !cap || !pios_absolute(base)) return -EINVAL_;
    if (text_len(base)>=cap) return -ENAMETOOLONG_;
    if (out!=base) copy_str(out,base);
    return 0;
}

static inline int pios_below(const char *candidate,const char *base)
{
    unsigned i=0;
    while (base[i] && candidate[i]==base[i]) i++;
    return !base[i] && (!candidate[i] || candidate[i]=='/');
}

static inline int pios_dir(char *out,unsigned cap,enum pios_scope scope,const char *app)
{
    const char *fixed=0, *var=0, *a=0, *b=0, *v;
    switch(scope){
    case PIOS_SYSCONFIG: fixed="/etc"; break;
    case PIOS_SYSSTATE: fixed="/var/lib"; break;
    case PIOS_SYSCACHE: fixed="/var/cache"; break;
    case PIOS_SYSLOG: fixed="/var/log"; break;
    case PIOS_SYSRUN: fixed="/run"; break;
    case PIOS_TMP: fixed="/tmp"; break;
    case PIOS_HOME: break;
    case PIOS_CONFIG: var="XDG_CONFIG_HOME"; a=".config"; break;
    case PIOS_CACHE: var="XDG_CACHE_HOME"; a=".cache"; break;
    case PIOS_STATE: var="XDG_STATE_HOME"; a=".local"; b="state"; break;
    case PIOS_DATA: var="XDG_DATA_HOME"; a=".local"; b="share"; break;
    case PIOS_RUNTIME: break;
    case PIOS_DOWNLOADS: a="Downloads"; break;
    case PIOS_PICTURES: a="Pictures"; break;
    default: return -EINVAL_;
    }
    int rc;
    if(fixed) rc=pios_copy_dir(out,cap,fixed);
    else {
        int uid=sys_getuid(); if(uid<0)return uid;
        char id[11], home[24], run[24];
        pios_account_id((unsigned)uid,id);
        pios_account_home((unsigned)uid,home);
        if(scope==PIOS_RUNTIME){
            copy_str(run,"/run/user/"); copy_str(run+10,id);
            v=getenv("XDG_RUNTIME_DIR");
            rc=pios_copy_dir(out,cap,pios_absolute(v)&&pios_below(v,run)?v:run);
        }else{
            /* UID changes need not scrub envp (raw execve); never reuse a
             * previous user's HOME/XDG values in a different numeric account. */
            v=getenv("HOME");
            const char *base=pios_absolute(v)&&(!uid||pios_below(v,home))?v:home;
            v=var?getenv(var):0;
            if(pios_absolute(v)&&(!uid||pios_below(v,home))) rc=pios_copy_dir(out,cap,v);
            else {
                rc=pios_copy_dir(out,cap,base);
                if (!rc && a) rc=pios_path(out,cap,out,a);
                if (!rc && b) rc=pios_path(out,cap,out,b);
            }
        }
    }
    if (!rc && app && *app) rc=pios_path(out,cap,out,app);
    return rc;
}

/* Recursive creation uses one bounded buffer, not a path-sized buffer per
 * level. Start at the leaf; numeric user directories need no parent listing. */
static inline int pios_mkdirs(const char *path)
{
    if (!pios_absolute(path)) return -EINVAL_;
    char buf[PROC_PATH]; copy_str(buf,path); unsigned n=text_len(buf), end=n;
    for (;;) {
        int fd=sys_open(buf,O_RDONLY|O_DIRECTORY);
        if(fd>=0){int rc=sys_close(fd);if(rc<0)return rc;break;}
        if(fd!=-ENOENT_)return fd;
        int rc=sys_mkdir(buf);
        if(!rc)break;
        if(rc==-EEXIST_) { fd=sys_open(buf,O_RDONLY|O_DIRECTORY);
            if(fd<0)return fd;rc=sys_close(fd);if(rc<0)return rc;break; }
        if(rc!=-ENOENT_ || n<=1) return rc;
        while(n>1 && buf[n-1]!='/')n--;
        if(n>1)n--;
        buf[n]=0;
    }
    while(n<end) {
        buf[n]=path[n]; ++n;
        while(n<end && path[n]!='/'){buf[n]=path[n];++n;}
        buf[n]=0;
        int rc=sys_mkdir(buf);
        if(rc==-EEXIST_){int fd=sys_open(buf,O_RDONLY|O_DIRECTORY);
            if(fd<0)return fd;rc=sys_close(fd);}
        if(rc<0)return rc;
    }
    return 0;
}
