#include "user.h"
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    (void)envp;
    if(argc>1&&str_eq(argv[1],"crash")){
        int f=sys_open("/sd/crashes",O_WRONLY|O_CREAT|O_APPEND);
        if(f<0)sys_exit(9);
        sys_write(f,"x",1);sys_close(f);sys_exit(7);
    }
    if(argc>1&&str_eq(argv[1],"group")){
        char *args[]={"worker","child",0};
        int pid=sys_spawn("/sd/worker.elf",2,args);
        if(pid<0)sys_exit(2);
    }
    put("worker started\n");
    for(;;)svc3(SYS_SLEEP_MS,1000,0,0);
}
