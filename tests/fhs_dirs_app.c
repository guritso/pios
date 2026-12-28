/* Disposable ELF for the real ARM process ABI; nothing here is installed. */
#include "dirs.h"
static char out[PROC_PATH];
#define CHECK(expr) do {if(!(expr)){put("FAIL ");put_uint(__LINE__);sys_exit(1);}}while(0)
void _start(int argc,char **argv,char **envp)
{
    (void)argc;(void)argv;env_init(envp);
    CHECK(str_eq(getenv("PATH"),PIOS_EXEC_PATH));
    CHECK(!pios_dir(out,sizeof out,PIOS_CONFIG,"clima") && str_eq(out,"/root/.config/clima"));
    CHECK(!pios_dir(out,sizeof out,PIOS_DATA,0) && str_eq(out,"/root/.local/share"));
    CHECK(!pios_dir(out,sizeof out,PIOS_STATE,0) && str_eq(out,"/root/.local/state"));
    CHECK(!pios_dir(out,sizeof out,PIOS_RUNTIME,"a") && str_eq(out,"/run/user/0/a"));
    CHECK(!pios_dir(out,sizeof out,PIOS_PICTURES,"Screenshots") && str_eq(out,"/root/Pictures/Screenshots"));
    CHECK(!pios_dir(out,sizeof out,PIOS_SYSSTATE,"demo") && str_eq(out,"/var/lib/demo"));
    CHECK(!pios_dir(out,sizeof out,PIOS_SYSCONFIG,"demo") && str_eq(out,"/etc/demo"));
    CHECK(!pios_dir(out,sizeof out,PIOS_DOWNLOADS,0) && str_eq(out,"/root/Downloads"));
    CHECK(!setenv("XDG_CONFIG_HOME","relative",1));
    CHECK(!pios_dir(out,sizeof out,PIOS_CONFIG,0) && str_eq(out,"/root/.config"));
    CHECK(!setenv("XDG_CONFIG_HOME","/root/override",1));
    CHECK(!pios_dir(out,sizeof out,PIOS_CONFIG,0) && str_eq(out,"/root/override"));
    CHECK(pios_dir(out,4,PIOS_PICTURES,0)==-ENAMETOOLONG_);
    CHECK(pios_dir(out,sizeof out,PIOS_CACHE,"..")==-EINVAL_);
    CHECK(pios_dir(out,sizeof out,PIOS_CACHE,"../escape")==-EINVAL_);
    CHECK(pios_path(out,sizeof out,"/root/../etc","x")==-EINVAL_);
    CHECK(pios_path(out,sizeof out,"/root","foo.")==-EINVAL_);
    CHECK(!pios_mkdirs("/sd/dirs/one/two") && !pios_mkdirs("/sd/dirs/one/two"));
    int fd=sys_open("/sd/dirs/conflict",O_WRONLY|O_CREAT|O_EXCL);CHECK(fd>=0);CHECK(!sys_close(fd));
    CHECK(pios_mkdirs("/sd/dirs/conflict")<0 && pios_mkdirs("/sd/dirs/conflict/kid")<0);
    /* An inherited root environment must not redirect files after setuid(). */
    CHECK(!sys_setgid(42) && !sys_setuid(1001));
    CHECK(!pios_dir(out,sizeof out,PIOS_HOME,0) && str_eq(out,"/home/1001"));
    CHECK(!pios_dir(out,sizeof out,PIOS_CONFIG,"a") && str_eq(out,"/home/1001/.config/a"));
    CHECK(!pios_dir(out,sizeof out,PIOS_RUNTIME,0) && str_eq(out,"/run/user/1001"));
    put("FHS SDK PASS"); sys_exit(0);
}
