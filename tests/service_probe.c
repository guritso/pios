#include "user.h"
#include "pios/stat.h"
/* Real long-running service output and a child sharing the same inherited
 * stdout/stderr descriptions. Deterministic contents allow exact image
 * checks, including partial-write handling. */
static char burst[1024],large[32768];
static int fill(int fd,char c,unsigned blocks) {
    for(unsigned i=0;i<sizeof burst;i++)burst[i]=c;
    for(unsigned i=0;i<blocks;i++){
        int n=sys_write(fd,burst,sizeof burst);
        if(n!=sizeof burst)return n<0?n:-EIO_;
        svc3(SYS_SLEEP_MS,1,0,0);
    }
    return 0;
}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    (void)envp;
    if(argc>1&&str_eq(argv[1],"childlog")){
        sys_exit(fill(2,'C',18)<0?21:0);
    }
    if(argc>1&&str_eq(argv[1],"managed")){
        int rc=fill(1,'A',32);
        if(rc<0)sys_exit(20);
        int fd=svc3(SYS_DUP,1,5,0);
        if(fd!=5 || svc3(SYS_FTRUNCATE,fd,0,0)!=-EPERM_ ||
           sys_lseek(fd,0,SEEK_SET_)!=-EPERM_ ||
           svc3(SYS_FCNTL,fd,PIOS_F_SETFL,O_WRONLY)!=-EPERM_)sys_exit(22);
        /* Spawn inherits descriptor refs; let the child rotate it while
         * the parent stays alive and keeps its independent duplicate. */
        char *args[]={"worker","childlog",0};
        int child=sys_spawn("/sd/worker.elf",2,args),status=0;
        if(child<=0||sys_waitpid(child,&status,0)!=child||status)sys_exit(23);
        if(fill(5,'B',30)<0)sys_exit(24);
        if(fill(2,'D',38)<0)sys_exit(25);
        sys_close(5);sys_exit(0);
    }
    if(argc>1&&str_eq(argv[1],"dual")){
        /* The application keeps its own active FAT writer throughout the
         * supervisor stdout rotation and appends again afterwards. */
        const char prefix[]="PIOS_SERVICE=";
        const char *name=0;
        for(char **entry=envp;*entry;entry++){
            unsigned n=0;
            while(n<sizeof prefix-1 && (*entry)[n]==prefix[n])n++;
            if(n==sizeof prefix-1){name=*entry+n;break;}
        }
        if(!name || text_len(name)>=PROC_NAME)sys_exit(31);
        char path[sizeof "/var/log/" + PROC_NAME + sizeof ".log"];
        copy_str(path,"/var/log/");
        copy_str(path+text_len(path),name);
        copy_str(path+text_len(path),".log");
        int app=sys_open(path,O_WRONLY|O_CREAT|O_APPEND);
        if(app<0 || fill(app,'I',1)<0)sys_exit(32);
        if(fill(1,'S',32)<0 || fill(2,'T',2)<0)sys_exit(33);
        if(fill(app,'J',1)<0 || sys_close(app)<0)sys_exit(34);
        sys_exit(0);
    }
    if(argc>1&&str_eq(argv[1],"partial")){
        for(unsigned i=0;i<sizeof large;i++)large[i]='L';
        if(sys_write(1,large,sizeof large)!=100)sys_exit(29);
        if(sys_write(1,large+100,sizeof large-100)!=sizeof large-100)sys_exit(30);
        sys_exit(0);
    }
    if(argc>1&&str_eq(argv[1],"large")){
        for(unsigned i=0;i<sizeof large;i++)large[i]='L';
        int n=sys_write(1,large,sizeof large);
        sys_exit(n==sizeof large?0:n==-ENOSPC_?27:28);
    }
    if(argc>1&&str_eq(argv[1],"once")){
        sys_exit(fill(1,'Z',1)<0?20:0);
    }
    if(argc>1&&str_eq(argv[1],"unmanaged")){
        sys_exit(fill(2,'U',70)<0?20:0);
    }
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
