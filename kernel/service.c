#include "pios/memory.h"
#include "pios.h"
#include "pios/proc.h"
#include "pios/service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct service *services;
struct managed_unit {
    struct service_unit_info info;
    unsigned request;
    struct managed_unit *next;
};
static struct managed_unit *managed;
static int supervisor, reload_requested;

int service_name_valid(const char *s)
{
    unsigned n=0;
    for (; *s; ++s, ++n) {
        unsigned c=(unsigned char)*s;
        if (n>=PROC_NAME-1 || (!(c>='a'&&c<='z') && !(c>='0'&&c<='9') &&
            !(n&&(c=='-'||c=='_'||c=='.')))) return 0;
    }
    return n!=0;
}
int service_is_builtin(const char *name)
{
    for (struct service *s=services;s;s=s->next)
        if (!strcmp(s->name,name)) return 1;
    return 0;
}
static struct managed_unit *find_unit(const char *name)
{
    for (struct managed_unit *u=managed;u;u=u->next)
        if (!strcmp(u->info.name,name)) return u;
    return NULL;
}
static struct managed_unit *add_unit(const char *name)
{
    struct managed_unit *u=kmalloc(MEM_PROCESS, sizeof *u);
    if (!u) return NULL;
    memset(u,0,sizeof *u);
    strcpy(u->info.name,name);
    struct managed_unit **tail=&managed;
    while(*tail)tail=&(*tail)->next;
    *tail=u;
    return u;
}
static const char *user_state(const struct managed_unit *u)
{
    static const char *const names[]={"inactive","starting","active","stopping","failed","backoff"};
    if(u->request==SERVICE_RESTART)return "restarting";
    if(u->request==SERVICE_START)return "starting";
    if(u->request==SERVICE_STOP)return "stopping";
    return names[u->info.state];
}
static int user_describe(struct managed_unit *u,char *out)
{
    int n=u->info.pid>0 ? snprintf(out,MSG,"%s %s pid=%d",u->info.name,user_state(u),u->info.pid)
                         : u->info.state==SERVICE_USER_FAILED ? snprintf(out,MSG,"%s %s status=%d",u->info.name,user_state(u),u->info.status)
                         : snprintf(out,MSG,"%s %s",u->info.name,user_state(u));
    return n<0||n>=MSG?-E2BIG_:0;
}
#ifdef PIOS_NOR_BOOT
static int supervisor_ready;
int service_user_ready(void) { return supervisor_ready; }
#endif
int service_user_owner(void) { return supervisor; }
int service_user_claim(int pid)
{
    if(pid<=0)return -EINVAL_;
    if(supervisor && supervisor!=pid)return -EBUSY_;
    supervisor=pid;return 0;
}
void service_user_release(int pid)
{
    if(pid!=supervisor)return;
    supervisor=reload_requested=0;
#ifdef PIOS_NOR_BOOT
    supervisor_ready=0;
#endif
    for(struct managed_unit *u=managed;u;u=u->next) {
        if(u->request||u->info.state!=SERVICE_OFF){u->info.status=128+SIGKILL;u->info.state=SERVICE_USER_FAILED;}
        u->request=0;u->info.pid=0;
    }
}
void service_user_reset(void)
{
    while(managed){struct managed_unit *next=managed->next;free(managed);managed=next;}
    supervisor=reload_requested=0;
#ifdef PIOS_NOR_BOOT
    supervisor_ready=0;
#endif
}
int service_user_publish(int pid,const struct service_unit_info *info)
{
    if(pid!=supervisor)return -EPERM_;
    if(!memchr(info->name,0,sizeof info->name)||!service_name_valid(info->name)||
       service_is_builtin(info->name)||info->state>SERVICE_USER_BACKOFF||info->pid<0)return -EINVAL_;
    struct managed_unit *u=find_unit(info->name);
    if(!u)u=add_unit(info->name);
    if(!u)return -ENOMEM_;
    int changed=u->info.state!=info->state||u->info.pid!=info->pid||u->info.status!=info->status;
    u->info=*info;
    if(changed)klog("service",u->info.name,user_state(u));
    return 0;
}
int service_user_pending(void)
{
    if(reload_requested)return 1;
    for(struct managed_unit *u=managed;u;u=u->next)if(u->request)return 1;
    return 0;
}
int service_user_next(int pid,struct service_unit_request *req)
{
    if(pid!=supervisor)return -EPERM_;
#ifdef PIOS_NOR_BOOT
    supervisor_ready=1;
#endif
    memset(req,0,sizeof *req);
    if(reload_requested){reload_requested=0;req->action=SERVICE_USER_RELOAD;return 1;}
    for(struct managed_unit *u=managed;u;u=u->next)if(u->request) {
        strcpy(req->name,u->info.name);req->action=u->request;u->request=0;return 1;
    }
    return 0;
}
int service_user_reload(void)
{
    if(!supervisor)return -ENODEV_;
    reload_requested=1;proc_wake_blocked();return 0;
}
int service_user_queue(const struct service_unit_request *req,int create,char *out)
{
    if(!memchr(req->name,0,sizeof req->name)||!service_name_valid(req->name)||
       service_is_builtin(req->name))return -EINVAL_;
    if(req->action!=SERVICE_START&&req->action!=SERVICE_STOP&&req->action!=SERVICE_RESTART)return -EINVAL_;
    struct managed_unit *u=find_unit(req->name);
    if(!u&&!create)return -ENOENT_;
    if(!supervisor)return -ENODEV_;
    if(!u)u=add_unit(req->name);
    if(!u)return -ENOMEM_;
    if(u->request)return -EBUSY_;
    u->request=req->action;
    proc_wake_blocked();
    return user_describe(u,out);
}

static const char *describe(struct service *s)
{
    static const char *const names[] = {"inactive", "starting", "active", "stopping"};
    if (s->failed)
        return "failed";
    if (s->request == SERVICE_RESTART)
        return "restarting";
    if (s->request == SERVICE_START)
        return "starting";
    if (s->request == SERVICE_STOP)
        return "stopping";
    return names[s->state()];
}

static void enqueue(struct service *s, unsigned op)
{
    s->failed = 0;
    s->request = op;
    s->since = uptime_ms;
}

int service_list_at(unsigned ordinal, char *out)
{
    struct service *s = services;
    while (s && ordinal) {
        s = s->next;
        ordinal--;
    }
    if (!s) {
        struct managed_unit *u=managed;
        while(u&&ordinal){u=u->next;ordinal--;}
        if(!u)return 0;
        int rc=user_describe(u,out);return rc?rc:1;
    }
    int len = snprintf(out, MSG, "%s %s", s->name, describe(s));
    return len < 0 || len >= MSG ? -E2BIG_ : 1;
}

int service_request(const char *name, unsigned op, char *out)
{
    if (op == SERVICE_LIST) {
        unsigned n = 0;
        for (struct service *s = services; s; s = s->next) {
            int len = snprintf(out + n, MSG - n, "%s%s %s", n ? "\n" : "", s->name,
                               describe(s));
            if (len < 0 || (unsigned)len >= MSG - n)
                return -EINVAL_;
            n += len;
        }
        for(struct managed_unit *u=managed;u;u=u->next) {
            char reply[MSG];int rc=user_describe(u,reply);
            if(rc)return rc;
            int len=snprintf(out+n,MSG-n,"%s%s",n?"\n":"",reply);
            if(len<0||(unsigned)len>=MSG-n)return -E2BIG_;
            n+=(unsigned)len;
        }
        return 0;
    }
    for (struct service *s = services; s; s = s->next) {
        if (strcmp(name, s->name))
            continue;
        if (op == SERVICE_STATUS) {
            if (s->detail && !s->request && !s->failed)
                s->detail(out);
            else
                snprintf(out, MSG, "%s %s", s->name, describe(s));
            return 0;
        }
        if (op != SERVICE_START && op != SERVICE_STOP && op != SERVICE_RESTART)
            return -EINVAL_;
        if (s->request)
            return -EBUSY_;
        enqueue(s, op);
        snprintf(out, MSG, "%s %s", s->name, describe(s));
        return 0;
    }
    struct managed_unit *u=find_unit(name);
    if (!u)return -ENOENT_;
    if(op==SERVICE_STATUS)return user_describe(u,out);
    struct service_unit_request req={.action=op};
    strcpy(req.name,name);
    return service_user_queue(&req,0,out);
}

static void advance(struct service *s)
{
    if (uptime_ms - s->since >= 15000)
        goto failed;
    enum service_state state = s->state();
    if (state == SERVICE_STARTING || state == SERVICE_STOPPING)
        return;
    if (s->request == SERVICE_RESTART && state == SERVICE_OFF)
        s->request = SERVICE_START;
    int on = s->request == SERVICE_START;
    if (state != (on ? SERVICE_ON : SERVICE_OFF)) {
        if (!s->power(on))
            goto failed;
        if (s->request == SERVICE_RESTART) {
            s->request = SERVICE_START;
            return;
        }
        if (s->state() != (on ? SERVICE_ON : SERVICE_OFF))
            return;
    }
    s->request = 0;
    klog("service", s->name, describe(s));
    if (s->boot_start) {
        s->boot_start = 0;
        console_boot_result(0, on ? "Started" : "Stopped", s->name);
    }
    return;
failed:
    s->request = 0;
    s->failed = 1;
    klog("service", s->name, "failed");
    if (s->boot_start) {
        s->boot_start = 0;
        console_boot_result(-1, "Start", s->name);
    }
}

void services_poll(void)
{
    if (!services)
        return;
    for (struct service *s = services; s; s = s->next) {
        if (s->request)
            advance(s);
        if (s->poll && s->state() == SERVICE_ON)
            s->poll(online);
    }
}

/* Register statically allocated drivers during initialization only. */
void service_register(struct service *s)
{
    struct service **tail = &services;
    while (*tail) {
        if (!strcmp((*tail)->name, s->name))
            return;
        tail = &(*tail)->next;
    }
    *tail = s;
    enqueue(s, SERVICE_START);
    s->boot_start = console_boot_initializing();
    if (s->boot_start) console_boot_status(1, "Starting", s->name);
}
