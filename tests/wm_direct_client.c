#include "cli.h"
#include "graphics.h"
#include "pios/input.h"
static uint16_t pixels[FB_WIDTH*FB_HEIGHT];
__attribute__((noreturn)) void _start(int argc,char **argv,char **env) {
    (void)argc;(void)argv;env_init(env);
    int fb=display_open("probe"),in=sys_open("/dev/input0",O_RDONLY);
    if(fb<0 || in<0 || sys_ioctl(fb,FBIO_IMMEDIATE,(void *)1))sys_exit(1);
    int go=1;
    unsigned n=0;
    for (;;) {
        int ready=svc3(SYS_IOCTL,fb,FBIO_WAIT_WRITABLE,FB_WAIT_INPUT|1000);
        if(ready<0 && ready!=-EAGAIN_ && ready!=-EINTR_ && ready!=-ETIMEDOUT_)sys_exit(2);
        struct input_poll poll;
        int rc;
        while((rc=sys_ioctl(in,INPUTIO_POLL,&poll))>0) {
            if(poll.event.type==INPUT_PRESS && poll.event.key=='5')go=0;
            if(poll.event.type==INPUT_PRESS && poll.event.key=='6')go=1;
        }
        if(rc<0)sys_exit(3);
        if (!go) { svc3(SYS_SLEEP_MS,1000,0,0);continue; }
        if(ready>0 && (ready&FB_READY_WRITE)) {
            pixels[0]=(uint16_t)(++n);
            pixels[1]=0xf800;pixels[FB_WIDTH]=0x07e0;pixels[FB_WIDTH+1]=0x001f;
            pixels[2047]=0x1234;pixels[2048]=0x5678;pixels[2049]=0xabcd;
            pixels[20479]=0xface; pixels[20480-160]=n;
            if(sys_write(fb,pixels,sizeof pixels)!=(int)sizeof pixels)sys_exit(4);
        }
    }
}
