#include "user.h"
#include "pios/input.h"
#include "pios/keys.h"
#include "pios/light.h"
#define CHECK(x) do{if(!(x))sys_exit(__LINE__);}while(0)
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    (void)envp;
    if(argc==2 && str_eq(argv[1],"idle-off"))sys_exit(svc3(SYS_LIGHT,LIGHT_IDLE_SET,0,0)?1:0);
    CHECK(sys_open(UINPUT_DEVICE,O_RDONLY)==-EINVAL_);
    int fd=sys_open(UINPUT_DEVICE,O_WRONLY);CHECK(fd>=0);
    CHECK(svc3(SYS_DUP,fd,(unsigned)-1,0)==-EINVAL_);
    uint16_t key=VITA_UNKNOWN;
    CHECK(sys_read(fd,&key,sizeof key)==-EBADF_);
    CHECK(sys_write(fd,&key,sizeof key)==-EINVAL_);
    key=0x11a;CHECK(sys_write(fd,&key,sizeof key)==-EINVAL_);
    key=VITA_OK;CHECK(sys_write(fd,&key,1)==-EINVAL_);
    struct uinput_text text;
    int rc=sys_ioctl(fd,UINPUTIO_TEXT_TARGET,&text.target);
    CHECK(rc==-ENODEV_ || rc==0);
    if(!rc){
        text.codepoint=10;CHECK(sys_ioctl(fd,UINPUTIO_TEXT,&text)==-EINVAL_);
        text.codepoint=127;CHECK(sys_ioctl(fd,UINPUTIO_TEXT,&text)==-EINVAL_);
        text.codepoint='Z';++text.target.generation;
        CHECK(sys_ioctl(fd,UINPUTIO_TEXT,&text)==-EPIPE_);
    }
    CHECK(sys_close(fd)==0);
    sys_exit(0);
}
