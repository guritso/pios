#pragma once
/* Device accounts currently have numeric IDs, not NSS/passwd records. No
 * heap, lookup or media access while preparing an exec or dropping an ID. */
#define PIOS_EXEC_PATH "/usr/bin:/bin"
static inline void pios_account_id(unsigned u,char out[11])
{
    char rev[10]; unsigned n=0;
    do { unsigned q=u/10u; rev[n++]=(char)('0'+u-q*10u); u=q; } while (u);
    unsigned i=0; while(n) out[i++]=rev[--n]; out[i]=0;
}
static inline void pios_acc_join(char *out,const char *a,const char *b)
{
    while((*out++=*a++)){} --out;
    while((*out++=*b++)){}
}
static inline void pios_account_home(unsigned uid,char home[24])
{
    char id[11];pios_account_id(uid,id);
    pios_acc_join(home,uid?"/home/":"/root",uid?id:"");
}
typedef int (*pios_emit_env)(const char *,const char *);
static inline int pios_account_environment(unsigned uid,pios_emit_env emit)
{
    char home[24], value[40], id[11]; pios_account_home(uid,home);pios_account_id(uid,id);
    int rc=emit("PATH",PIOS_EXEC_PATH);
    if(!rc)rc=emit("HOME",home);
    if(!rc)rc=emit("USER",uid?id:"root");
    if(!rc)rc=emit("LOGNAME",uid?id:"root");
    static const struct {const char *key,*tail;} entries[]={
        {"XDG_CONFIG_HOME","/.config"},{"XDG_CACHE_HOME","/.cache"},
        {"XDG_DATA_HOME","/.local/share"},{"XDG_STATE_HOME","/.local/state"}
    };
    for(unsigned i=0;!rc&&i<sizeof entries/sizeof *entries;i++){
        pios_acc_join(value,home,entries[i].tail);rc=emit(entries[i].key,value);
    }
    if(!rc){pios_acc_join(value,"/run/user/",id);rc=emit("XDG_RUNTIME_DIR",value);}
    return rc;
}
