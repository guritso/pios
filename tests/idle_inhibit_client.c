#include "user.h"
#include "env.h"
#include "pios/display.h"
#include "pios/light.h"
#include "pios/wm.h"
#include "pios/input.h"
static unsigned short pixels[FB_BYTES/2];
static int journal=-1;
#define ASSERT(x) do{if(!(x)){if(journal>=0){char s[17];unsigned n=0,l=__LINE__;do{s[n++]='0'+l%10;l/=10;}while(l);sys_write(journal,"FAIL ",5);while(n)sys_write(journal,s+(--n),1);sys_write(journal,"\n",1);sys_close(journal);}sys_exit(97);}}while(0)
static void note(const char *s){unsigned n=0;while(s[n])n++;sys_write(journal,s,n);}
static int ioctlv(int fd,unsigned op,unsigned arg){return svc3(SYS_IOCTL,fd,op,arg);}
static void nap(unsigned ms){svc3(SYS_SLEEP_MS,ms,0,0);}
static int lightop(unsigned n){return svc3(SYS_LIGHT,n,0,0);}
static int state(void){return lightop(LIGHT_IDLE_STATE_READ);}
static int inhibitor(void){return lightop(LIGHT_IDLE_INHIBITOR_READ);}
static int explicit_wake(void){
    int fd=sys_open(UINPUT_DEVICE,O_WRONLY);if(fd<0)return fd;
    int rc=ioctlv(fd,UINPUTIO_ACTIVITY,0);sys_close(fd);return rc;
}
static int spawn(const char *mode){char *args[]={"idleprobe",(char *)mode,0};return spawnve_flags("/sd/idleprobe.elf",2,args,0,SPAWN_NEW_PGROUP);}
static void child(int wants)
{
    int fb=sys_open("/dev/fb0",O_WRONLY),in=sys_open("/dev/input0",O_RDONLY);
    ASSERT(fb>=0&&in>=0);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_SET,wants)==0);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_GET,0)==wants);
    pixels[0]=0xffff;
    ASSERT(sys_write(fb,pixels,FB_BYTES)==FB_BYTES);
    for(;;){struct input_event e;ASSERT(sys_read(in,&e,sizeof e)==sizeof e);if(e.type==INPUT_PRESS&&e.key=='c'){sys_close(fb);sys_close(in);sys_exit(0);}}
}
static void ready(int wm,int id)
{
    for(unsigned i=0;i<400;i++){struct wm_client c={.after=(unsigned)id-1};if(sys_ioctl(wm,WMIO_NEXT,&c)==1&&c.pid==(unsigned)id&&c.revision>=2)return;nap(10);}
    ASSERT(0);
}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    (void)envp;
    if(argc==2){child(str_eq(argv[1],"hold"));sys_exit(1);}
    journal=sys_open("/sd/idleresult",O_WRONLY|O_CREAT|O_TRUNC);ASSERT(journal>=0);
    int self=svc3(SYS_GETPID,0,0,0);
    int fb=sys_open("/dev/fb0",O_WRONLY), in=sys_open("/dev/input0",O_RDONLY);
    ASSERT(fb>=0);
    ASSERT(in>=0);
    ASSERT(lightop(LIGHT_IDLE_DIM_READ)==1&&lightop(LIGHT_IDLE_OFF_READ)==3);
    ASSERT(explicit_wake()==0);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_GET,0)==0);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_SET,2)==-EINVAL_);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_GET,1)==-EINVAL_);
    ASSERT(ioctlv(journal,FBIO_KEEP_AWAKE_SET,1)<0);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_SET,1)==0);
    ASSERT(inhibitor()==self&&ioctlv(fb,FBIO_KEEP_AWAKE_GET,0)==1);
    nap(3300);ASSERT(state()==LIGHT_IDLE_AWAKE);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_SET,0)==0&&inhibitor()==0);
    nap(1200);ASSERT(state()==LIGHT_IDLE_DIM);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_SET,1)==0);nap(100);ASSERT(state()==LIGHT_IDLE_AWAKE);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_SET,0)==0);nap(3300);ASSERT(state()==LIGHT_IDLE_OFF);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_SET,1)==0);nap(100);ASSERT(inhibitor()==self&&state()==LIGHT_IDLE_OFF);
    ASSERT(explicit_wake()==0&&state()==LIGHT_IDLE_AWAKE);
    note("physical FD hold, release timers, DIM restore, no unsolicited OFF wake, invalid ops OK\n");
    int wm=sys_open(WM_DEVICE,O_RDWR);ASSERT(wm>=0);
    int a=spawn("hold"),b=spawn("normal");ASSERT(a>0&&b>0);ready(wm,a);ready(wm,b);
    ASSERT(ioctlv(wm,WMIO_FOCUS,a)==0&&inhibitor()==a);
    ASSERT(ioctlv(wm,WMIO_DIRECT,a)==0);
    nap(3300);ASSERT(state()==LIGHT_IDLE_AWAKE);
    ASSERT(ioctlv(wm,WMIO_FOCUS,b)==0&&inhibitor()==0); /* compositor hold must not leak */
    nap(1200);ASSERT(state()==LIGHT_IDLE_DIM);
    nap(2100);ASSERT(state()==LIGHT_IDLE_OFF);
    ASSERT(ioctlv(wm,WMIO_FOCUS,a)==0&&inhibitor()==a);nap(100);ASSERT(state()==LIGHT_IDLE_OFF);
    ASSERT(explicit_wake()==0);
    ASSERT(svc3(SYS_KILL_POSIX,a,SIGSTOP,0)==0);nap(100);ASSERT(inhibitor()==0);
    nap(1200);ASSERT(state()==LIGHT_IDLE_DIM);
    ASSERT(svc3(SYS_KILL_POSIX,a,SIGCONT,0)==0);nap(100);ASSERT(inhibitor()==a&&state()==LIGHT_IDLE_AWAKE);
    ASSERT(ioctlv(fb,FBIO_KEEP_AWAKE_SET,0)==0);
    struct input_event key={INPUT_PRESS,'c',0};
    ASSERT(sys_ioctl(wm,WMIO_KEY,&key)==0);
    int status; ASSERT(sys_wait(a,&status)==a&&status==0&&inhibitor()==0);
    ASSERT(ioctlv(wm,WMIO_FOCUS,b)==0&&inhibitor()==0);
    ASSERT(sys_ioctl(wm,WMIO_KEY,&key)==0);ASSERT(sys_wait(b,&status)==b&&status==0);
    ASSERT(sys_close(wm)==0);ASSERT(sys_close(in)==0);ASSERT(sys_close(fb)==0&&inhibitor()==0);
    ASSERT(lightop(LIGHT_IDLE_DIM_READ)==1&&lightop(LIGHT_IDLE_OFF_READ)==3);
    note("WM focus-scoped lease, nonfocused hold ignored, stopped/resumed owner, close/revoke and persistent policy unchanged OK\nPASS\n");
    sys_close(journal);sys_exit(0);
}
