#pragma once
/* User-mode service supervisor: literal unit files, one process group per
 * service, real child status and timed restart. Nothing here runs in kernel. */
#include "pios/service.h"
#include "dirs.h"

#define UNIT_DIR "/etc/services"
#define UNIT_EXT ".conf"
#define ENABLE_EXT ".enable"
enum { RESTART_NO, RESTART_FAILURE, RESTART_ALWAYS };
struct run_unit {
    struct run_unit *next;
    struct service_unit_info info;
    unsigned desired, stopping, restart, delay, due, timed;
};
struct unit_config {
    char *exec, *cwd, *log, *argv[PROC_ARGC+1];
    unsigned argc, restart, delay;
};
static struct run_unit *run_units;
static unsigned char *unit_page;
static unsigned unit_page_used;
static char unit_text[PROC_ARG_BYTES+3*PROC_PATH+128];

static int unit_valid_name(const char *s)
{
    unsigned n=0;
    for(;*s;s++,n++){
        unsigned c=(unsigned char)*s;
        if(n>=PROC_NAME-1||(!(c>='a'&&c<='z')&&!(c>='0'&&c<='9')&&
           !(n&&(c=='-'||c=='_'||c=='.'))))return 0;
    }
    return n>0;
}
static int unit_path(const char *name,const char *ext,char *out)
{
    if(!unit_valid_name(name))return -EINVAL_;
    copy_str(out,UNIT_DIR "/");
    copy_str(out+text_len(out),name);copy_str(out+text_len(out),ext);
    return 0;
}
static int unit_exists(const char *name,const char *ext)
{
    char path[PROC_PATH];
    int rc=unit_path(name,ext,path);if(rc)return rc;
    int fd=sys_open(path,O_RDONLY);
    if(fd<0)return fd;
    sys_close(fd);return 0;
}
static int unit_enable(const char *name,int enabled)
{
    int rc=unit_exists(name,UNIT_EXT);if(rc)return rc;
    char path[PROC_PATH];unit_path(name,ENABLE_EXT,path);
    if(!enabled){rc=sys_unlink(path);return rc==-ENOENT_?0:rc;}
    int fd=sys_open(path,O_WRONLY|O_CREAT|O_EXCL);
    if(fd==-EEXIST_)return 0;
    return fd<0?fd:sys_close(fd);
}
static unsigned unit_now(void){return (unsigned)svc3(SYS_TIMES,0,0,0);}
static int unit_publish(struct run_unit *u,unsigned state,int status)
{
    u->info.state=state;u->info.status=status;
    return svc3(SYS_SERVICE,SERVICE_USER_PUBLISH,(uintptr_t)&u->info,0);
}
static struct run_unit *unit_find(const char *name)
{
    for(struct run_unit *u=run_units;u;u=u->next)if(str_eq(u->info.name,name))return u;
    return 0;
}
static struct run_unit *unit_get(const char *name)
{
    struct run_unit *u=unit_find(name);if(u)return u;
    if(!unit_page||unit_page_used+sizeof *u>4096){
        long addr=svc3(SYS_ALLOC_PAGE,0,0,0);if(addr<0)return 0;
        unit_page=(unsigned char *)(uintptr_t)addr;unit_page_used=0;
    }
    u=(void *)(unit_page+unit_page_used);unit_page_used+=sizeof *u;
    *u=(struct run_unit){0};copy_str(u->info.name,name);
    u->next=run_units;run_units=u;
    return u;
}
static int unit_read(const char *name,struct unit_config *c)
{
    char path[PROC_PATH];int rc=unit_path(name,UNIT_EXT,path);if(rc)return rc;
    int fd=sys_open(path,O_RDONLY);if(fd<0)return fd;
    unsigned used=0;
    while(used<sizeof unit_text-1){
        int n=sys_read(fd,unit_text+used,sizeof unit_text-1-used);
        if(n<0){sys_close(fd);return n;}if(!n)break;used+=(unsigned)n;
    }
    if(used==sizeof unit_text-1){char extra;int n=sys_read(fd,&extra,1);if(n){sys_close(fd);return n<0?n:-E2BIG_;}}
    sys_close(fd);
    for(unsigned i=0;i<used;i++)if((unsigned char)unit_text[i]<32&&unit_text[i]!='\n'&&unit_text[i]!='\r'&&unit_text[i]!='\t')return -EINVAL_;
    unit_text[used]=0;*c=(struct unit_config){.cwd="/root",.delay=1000,.argc=1};
    unsigned seen=0;
    for(char *p=unit_text;*p;){
        char *line=p;while(*p&&*p!='\n')p++;
        if(*p)*p++=0;
        unsigned len=text_len(line);if(len&&line[len-1]=='\r')line[len-1]=0;
        if(!*line||*line=='#')continue;
        char *value=line;while(*value&&*value!='=')value++;
        if(!*value)return -EINVAL_;
        *value++=0;
        if(str_eq(line,"exec")){if(seen&1||*value!='/')return -EINVAL_;seen|=1;c->exec=value;}
        else if(str_eq(line,"arg")){if(c->argc>=PROC_ARGC)return -E2BIG_;c->argv[c->argc++]=value;}
        else if(str_eq(line,"cwd")){if(seen&2||*value!='/')return -EINVAL_;seen|=2;c->cwd=value;}
        else if(str_eq(line,"log")){if(seen&4||(*value!='/'&&!str_eq(value,"none")))return -EINVAL_;seen|=4;c->log=value;}
        else if(str_eq(line,"restart")){
            if(seen&8)return -EINVAL_;seen|=8;
            if(str_eq(value,"no"))c->restart=RESTART_NO;
            else if(str_eq(value,"on-failure"))c->restart=RESTART_FAILURE;
            else if(str_eq(value,"always"))c->restart=RESTART_ALWAYS;
            else return -EINVAL_;
        }else if(str_eq(line,"restart_ms")){
            if(seen&16||!parse_u32(value,&c->delay)||c->delay<100||c->delay>0x7fffffffu)return -EINVAL_;
            seen|=16;
        }else return -EINVAL_;
    }
    if(!c->exec)return -EINVAL_;
    c->argv[0]=c->exec;c->argv[c->argc]=0;
    return 0;
}
static int unit_stdio(void)
{
    int fd=sys_open("/dev/null",O_RDWR);
    if(fd<0)return fd;
    int rc=0;
    for(int i=0;i<3&&!rc;i++)if(fd!=i)rc=svc3(SYS_DUP,fd,i,0)<0?-EIO_:0;
    if(fd>2)sys_close(fd);
    return rc;
}
static void unit_start(struct run_unit *u)
{
    if(u->info.pid>0)return;
    u->desired=1;u->stopping=u->timed=0;
    struct unit_config c;
    int rc=unit_read(u->info.name,&c);
    if(rc){u->desired=0;unit_publish(u,SERVICE_USER_FAILED,rc);return;}
    u->restart=c.restart;u->delay=c.delay;
    rc=sys_chdir(c.cwd);
    if(rc&&!str_eq(c.cwd,"/root"))goto failed;
    if(rc){rc=sys_chdir("/tmp");if(rc)goto failed;}
    if(c.log&&!str_eq(c.log,"none")){
        char managed[sizeof "/var/log/" + PROC_NAME + sizeof ".stdio.log"];
        copy_str(managed,"/var/log/");
        copy_str(managed+text_len(managed),u->info.name);
        char *suffix=managed+text_len(managed);
        copy_str(suffix,".log");
        int bounded=str_eq(c.log,managed);
        if(!bounded){
            copy_str(suffix,".stdio.log");
            bounded=str_eq(c.log,managed);
        }
        int flags=O_WRONLY|O_CREAT|O_APPEND;
        if(bounded){
            rc=pios_mkdirs("/var/log");
            if(rc<0)goto failed;
            flags|=O_PIOS_SERVICE_LOG;
        }
        int fd=sys_open(c.log,flags);
        if(fd<0){rc=fd;goto failed;}
        int a=svc3(SYS_DUP,fd,1,0),b=svc3(SYS_DUP,fd,2,0);
        sys_close(fd);
        if(a<0||b<0){rc=a<0?a:b;unit_stdio();goto failed;}
    }
    /* Use the supervisor's boot account, never the requesting SSH session's
     * environment. Distinguish this named service from a personal login. */
    rc=setenv("PIOS_SERVICE",u->info.name,1);
    if(!rc)rc=spawnve_flags(c.exec,c.argc,c.argv,environ,SPAWN_NEW_PGROUP);
    unit_stdio();
    if(rc>0){u->info.pid=rc;unit_publish(u,SERVICE_ON,0);return;}
failed:
    if(u->restart!=RESTART_NO){u->due=unit_now()+u->delay;u->timed=1;unit_publish(u,SERVICE_USER_BACKOFF,rc);}
    else{u->desired=0;unit_publish(u,SERVICE_USER_FAILED,rc);}
}
static void unit_stop(struct run_unit *u,int restart)
{
    u->desired=restart;
    if(u->info.pid<=0){u->timed=0;if(restart)unit_start(u);else unit_publish(u,SERVICE_OFF,0);return;}
    if(!u->stopping){
        svc3(SYS_KILL_POSIX,-u->info.pid,SIGTERM,0);
        u->due=unit_now()+3000;u->timed=1;u->stopping=1;
    }
    unit_publish(u,SERVICE_STOPPING,0);
}
static void unit_reap(void)
{
    for(;;){
        int status=0,pid=sys_waitpid(-1,&status,WAIT_NOHANG);
        if(pid<=0)return;
        for(struct run_unit *u=run_units;u;u=u->next)if(u->info.pid==pid){
            /* A service's process group belongs to that service even when
             * its leader exits first. Never leave children behind. */
            svc3(SYS_KILL_POSIX,-pid,SIGKILL,0);
            u->info.pid=0;u->timed=0;
            if(u->stopping){u->stopping=0;if(u->desired)unit_start(u);else unit_publish(u,SERVICE_OFF,0);}
            else if(u->desired&&(u->restart==RESTART_ALWAYS||(status&&u->restart==RESTART_FAILURE))){
                u->due=unit_now()+u->delay;u->timed=1;unit_publish(u,SERVICE_USER_BACKOFF,status);
            }else{u->desired=0;unit_publish(u,status?SERVICE_USER_FAILED:SERVICE_OFF,status);}
            break;
        }
    }
}
static void unit_scan(int boot)
{
    (void)sys_mkdir(UNIT_DIR); /* Existing/missing SD: open reports reality. */
    int fd=sys_open(UNIT_DIR,O_RDONLY|O_DIRECTORY);
    if(fd<0)return;
    char entry[256];int kind;
    while((kind=sys_getdents_full(fd,entry,sizeof entry))>0){
        unsigned n=text_len(entry);if(kind!=1||n<=5||n-5>=PROC_NAME)continue;
        for(unsigned i=0;i<n;i++)if(entry[i]>='A'&&entry[i]<='Z')entry[i]+='a'-'A';
        if(!str_eq(entry+n-5,UNIT_EXT))continue;entry[n-5]=0;
        if(!unit_valid_name(entry))continue;
        struct run_unit *u=unit_find(entry);
        if(!u){
            u=unit_get(entry);if(!u)break;
            if(unit_publish(u,SERVICE_OFF,0)<0)continue;
            if(boot&&!unit_exists(entry,ENABLE_EXT))unit_start(u);
        }
    }
    sys_close(fd);
}
static unsigned unit_timers(void)
{
    unsigned now=unit_now(),wait=UINT32_MAX;
    for(struct run_unit *u=run_units;u;u=u->next)if(u->timed){
        if((int32_t)(now-u->due)>=0){
            u->timed=0;
            if(u->stopping&&u->info.pid>0)svc3(SYS_KILL_POSIX,-u->info.pid,SIGKILL,0);
            else if(u->desired)unit_start(u);
        }
        if(u->timed){now=unit_now();unsigned delay=(int32_t)(u->due-now)>0?u->due-now:0;if(delay<wait)wait=delay;}
    }
    return wait;
}
static void serviced_main(void)
{
    if(svc3(SYS_SERVICE,SERVICE_USER_CLAIM,0,0)<0)sys_exit(1);
    if(unit_stdio()<0)sys_exit(1);
    unit_scan(1);
    for(;;){
        unit_reap();
        struct service_unit_request req;
        int rc=svc3(SYS_SERVICE,SERVICE_USER_NEXT,(uintptr_t)&req,0);
        if(rc<0)sys_exit(1);
        if(rc>0){
            if(req.action==SERVICE_USER_RELOAD)unit_scan(0);
            else{
                struct run_unit *u=unit_get(req.name);
                if(!u){struct service_unit_info info={.state=SERVICE_USER_FAILED,.status=-ENOMEM_};copy_str(info.name,req.name);svc3(SYS_SERVICE,SERVICE_USER_PUBLISH,(uintptr_t)&info,0);}
                else if(req.action==SERVICE_START){
                    u->desired=1;
                    if(u->stopping){}else if(u->info.pid)unit_publish(u,SERVICE_ON,0);else unit_start(u);
                }else unit_stop(u,req.action==SERVICE_RESTART);
            }
            continue;
        }
        unsigned ms=unit_timers();
        svc3(SYS_SERVICE,SERVICE_USER_WAIT,ms,0);
    }
}
