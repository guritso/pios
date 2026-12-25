/* Exercises the display protocol from real ARM user mode. No test-only IOCTL. */
#include "user.h"
#include "env.h"
#include "pios/display.h"
#include "pios/input.h"
#include "pios/wm.h"
static unsigned short pixels[FB_WIDTH*FB_HEIGHT];
static int wm, journal=-1;
#define ASSERT(x) do { if(!(x)){ if(journal>=0){char s[17];unsigned n=0,l=__LINE__; do{s[n++]='0'+l%10;l/=10;}while(l); sys_write(journal,"FAIL ",5); while(n)sys_write(journal,s+(--n),1);sys_write(journal,"\n",1);sys_close(journal);} sys_exit(97); } }while(0)
static void note(const char *s) { unsigned n=0;while(s[n])n++; sys_write(journal,s,n); }
static void pause_ms(unsigned n){svc3(SYS_SLEEP_MS,n,0,0);}
static int ioctlv(int fd,unsigned op,unsigned v){return svc3(SYS_IOCTL,fd,op,v);}
static unsigned pid(void){return svc3(SYS_GETPID,0,0,0);}
static int next(unsigned after,struct wm_client *c){c->after=after;return sys_ioctl(wm,WMIO_NEXT,c);}
static int get(unsigned id, struct wm_client *c){return next(id-1,c)==1 && c->pid==id;}
static void changed(unsigned id,unsigned rev) {
    struct wm_client c;
    for(unsigned i=0;i<480;i++) { if(get(id,&c) && c.revision>rev)return; pause_ms(10); }
    ASSERT(0);
}
static int spawn(const char *arg,unsigned flags) {
    char *args[]={"wmprobe",(char *)arg,0};
    return spawnve_flags("/sd/wmprobe.elf",2,args,0,flags);
}
static void client(void) {
    unsigned self=pid();
    int fb=sys_open("/dev/fb0",O_WRONLY),in=sys_open("/dev/input0",O_RDONLY);
    ASSERT(fb>=0 && in>=0);
    ASSERT((unsigned)svc3(SYS_GETPGRP,0,0,0)==self);
    /* Neither the parent's devices nor its server capability are inherited. */
    ASSERT(sys_open(WM_DEVICE,O_RDWR)==-EBUSY_);
    for(unsigned i=0;i<FB_WIDTH*FB_HEIGHT;i++) pixels[i]=self+i;
    ASSERT(sys_write(fb,pixels,FB_BYTES)==FB_BYTES);
    for(;;){
        struct input_event e;
        ASSERT(sys_read(in,&e,sizeof e)==sizeof e);
        if(e.type!=INPUT_PRESS)continue;
        if(e.key=='g'){
            ASSERT(ioctlv(fb,FBIO_SET_GEOMETRY,DISPLAY_GEOMETRY(128,160))==0);
            ASSERT(ioctlv(fb,FBIO_GET_GEOMETRY,0)==DISPLAY_GEOMETRY(128,160));
            int ready=sys_open("/sd/wmgeometryready",O_WRONLY|O_CREAT|O_TRUNC);
            ASSERT(ready>=0 && sys_close(ready)==0);
            continue;
        }
        if(e.key=='w'){
            for(unsigned i=0;i<FB_WIDTH*FB_HEIGHT;i++)pixels[i]=0x4000+(i&0x3fff);
            ASSERT(sys_write(fb,pixels,FB_BYTES)==FB_BYTES);
            continue;
        }
        pixels[13*FB_WIDTH+17]=e.key;
        if(e.key==0x5a && e.ms!=123)sys_exit(98);
        ASSERT(sys_write(fb,pixels,FB_BYTES)==FB_BYTES);
    }
}
static void copy(unsigned id,unsigned x,unsigned y,unsigned w,unsigned h,unsigned stride) {
    struct wm_copy c={id,x,y,w,h,stride,pixels};
    ASSERT(sys_ioctl(wm,WMIO_COPY,&c)==0);
}
static void lifecycle(unsigned id,unsigned sig){ struct wm_signal s={id,sig}; ASSERT(sys_ioctl(wm,WMIO_SIGNAL,&s)==0); }
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp) {
    (void)envp;
    if(argc==2 && str_eq(argv[1],"client")) { client(); sys_exit(1); }
    if(argc==2 && str_eq(argv[1],"auxcheck")) {
        struct local_bind b={'0',"/bin/uptime"};
        int rc=sys_ioctl(0,TIOCSLOCALBIND,&b);
        sys_exit(rc==-EPERM_ || rc==-ENOTTY_?0:1);
    }
    if(argc==2 && str_eq(argv[1],"shared")) {
        ASSERT(sys_open("/dev/fb0",O_WRONLY)==-EACCES_);
        ASSERT(sys_open("/dev/input0",O_RDONLY)==-EACCES_);
        sys_exit(31);
    }
    if(argc==2 && str_eq(argv[1],"seat")) {
        int fb=sys_open("/dev/fb0",O_WRONLY),in=sys_open("/dev/input0",O_RDONLY);
        wm=sys_open(WM_DEVICE,O_RDWR); ASSERT(fb>=0 && in>=0 && wm>=0);
        int child=spawn("client",SPAWN_NEW_PGROUP); ASSERT(child>0); changed(child,1);
        ASSERT(ioctlv(wm,WMIO_FOCUS,child)==0);
        copy(child,0,0,FB_WIDTH,FB_HEIGHT,FB_WIDTH);
        ASSERT(sys_write(fb,pixels,FB_BYTES)==FB_BYTES);
        for(;;){struct input_poll event; while(sys_ioctl(in,INPUTIO_POLL,&event)==1){} pause_ms(10);}
    }
    journal=sys_open("/sd/wmresult",O_WRONLY|O_CREAT|O_TRUNC);
    ASSERT(journal>=0);
    ASSERT(sys_open(WM_DEVICE,O_RDWR)==-EACCES_);
    int fb=sys_open("/dev/fb0",O_WRONLY); ASSERT(fb>=0);
    ASSERT(sys_open(WM_DEVICE,O_RDWR)==-EACCES_);
    int in=sys_open("/dev/input0",O_RDONLY); ASSERT(in>=0);
    struct local_bind b={'0',"/bin/uptime"};
    ASSERT(sys_ioctl(0,TIOCSLOCALBIND,&b)==-EPERM_);
    wm=sys_open(WM_DEVICE,O_RDWR); ASSERT(wm>=0);
    ASSERT(svc3(SYS_DUP,wm,(unsigned)-1,0)==-EINVAL_);
    int status;
    int same=spawn("shared",0); ASSERT(same>0 && sys_wait(same,&status)==same && status==31);
    note("ownership OK\n");
    enum { WINDOWS=9 }; int clients[WINDOWS];
    for(unsigned i=0;i<WINDOWS;i++) {
        clients[i]=spawn("client",SPAWN_NEW_PGROUP); ASSERT(clients[i]>0);
        changed(clients[i],1);
    }
    struct wm_client info;
    unsigned cursor=0, count=0;
    while(next(cursor,&info)==1) {
        ASSERT(info.pid>cursor && info.pgid==info.pid);
        cursor=info.pid; count++;
    }
    ASSERT(count==WINDOWS);
    for(unsigned i=0;i<WINDOWS;i++) {
        unsigned id=clients[i];
        copy(id,0,0,FB_WIDTH,FB_HEIGHT,FB_WIDTH);
        ASSERT(pixels[0]==id && pixels[2048]==(unsigned short)(id+2048) &&
               pixels[FB_WIDTH*FB_HEIGHT-1]==(unsigned short)(id+FB_WIDTH*FB_HEIGHT-1));
        ASSERT(get(id,&info) && !info.dh && !info.dw);
    }
    note("nine independent 40KiB surfaces OK\n");
    struct wm_copy bad={clients[0],FB_WIDTH-1,0,2,1,2,pixels};
    ASSERT(sys_ioctl(wm,WMIO_COPY,&bad)==-EINVAL_);
    ASSERT(ioctlv(wm,WMIO_FOCUS,clients[0])==0);
    copy(clients[0],0,0,FB_WIDTH,FB_HEIGHT,FB_WIDTH);
    struct input_event key={INPUT_PRESS,0x5a,123};
    ASSERT(get(clients[0],&info)); unsigned rev=info.revision;
    ASSERT(sys_ioctl(wm,WMIO_KEY,&key)==0);
    changed(clients[0],rev);
    ASSERT(get(clients[0],&info)&&info.dx==0&&info.dy==13&&info.dw==FB_WIDTH&&info.dh==1);
    copy(clients[0],17,13,1,1,1); ASSERT(pixels[0]==0x5a);
    ASSERT(get(clients[0],&info)&&info.dh==1);
    copy(clients[0],0,13,FB_WIDTH,1,FB_WIDTH);
    ASSERT(get(clients[0],&info)&&!info.dh);
    copy(clients[1],17,13,1,1,1);
    ASSERT(pixels[0]==(unsigned short)(clients[1]+13*FB_WIDTH+17));
    ioctlv(wm,WMIO_WAIT,0);
    struct input_poll p;
    while(sys_ioctl(in,INPUTIO_POLL,&p)==1){}
    ASSERT(ioctlv(wm,WMIO_WAIT,123)==0);
    note("focus isolation, partial stride, cumulative damage and idle wait OK\n");
    unsigned id=clients[0],left=DISPLAY_GEOMETRY(FB_WIDTH,FB_HEIGHT),portrait=DISPLAY_GEOMETRY(128,160);
    ASSERT((unsigned)ioctlv(wm,WMIO_GEOMETRY,id)==left);
    ASSERT(ioctlv(wm,WMIO_DIRECT,id)==0);
    pause_ms(100);
    ASSERT(svc3(SYS_DISPLAY_CAPTURE,(uintptr_t)pixels,FB_BYTES,0)==0);
    for(unsigned i=0;i<FB_WIDTH*FB_HEIGHT;i++)
        ASSERT(pixels[i]==(i==13*FB_WIDTH+17?0x5a:(unsigned short)(id+i)));
    ASSERT(get(id,&info));rev=info.revision;
    key.key='g';
    ASSERT(sys_ioctl(wm,WMIO_KEY,&key)==0);
    int ready=-1;
    for(unsigned i=0;i<480;i++){
        ready=sys_open("/sd/wmgeometryready",O_RDONLY);
        if(ready>=0)break;
        pause_ms(10);
    }
    ASSERT(ready>=0 && sys_close(ready)==0);
    pause_ms(100);
    ASSERT((unsigned)ioctlv(wm,WMIO_GEOMETRY,id)==left && get(id,&info) && info.revision==rev);
    ASSERT(svc3(SYS_DISPLAY_CAPTURE,(uintptr_t)pixels,FB_BYTES,0)==0);
    for(unsigned i=0;i<FB_WIDTH*FB_HEIGHT;i++)
        ASSERT(pixels[i]==(i==13*FB_WIDTH+17?0x5a:(unsigned short)(id+i)));
    key.key='w';
    ASSERT(sys_ioctl(wm,WMIO_KEY,&key)==0);changed(id,rev);
    ASSERT((unsigned)ioctlv(wm,WMIO_GEOMETRY,id)==portrait);
    pause_ms(100);
    ASSERT(svc3(SYS_DISPLAY_CAPTURE,(uintptr_t)pixels,FB_BYTES,0)==0);
    /* The newly published portrait is now fitted in the landscape output;
     * exactly the committed pixels, not the zeroed former backing. */
    for(unsigned y=0;y<128;y++)for(unsigned x=0;x<160;x++){
        unsigned want=x>=29 && x<131?0x4000+(((y*160/128)*128+(x-29)*128/102)&0x3fff):0;
        ASSERT(pixels[y*160+x]==want);
    }
    ASSERT(ioctlv(wm,WMIO_DIRECT,0)==0);
    copy(id,0,0,128,160,128);
    for(unsigned i=0;i<FB_WIDTH*FB_HEIGHT;i++)ASSERT(pixels[i]==0x4000+(i&0x3fff));
    note("atomic SET/GET and published WM geometry, retained direct scene, portrait COPY and fit OK\n");
    lifecycle(clients[0],SIGTERM);
    ASSERT(sys_wait(clients[0],&status)==clients[0] && status==128+SIGTERM);
    ASSERT(!get(clients[0],&info) && get(clients[1],&info));
    /* Explicit revocation: old clients receive SIGHUP, close + subsequent
     * wait free pages; a fresh direct session can then acquire the seat. */
    ASSERT(sys_close(wm)==0);
    for(unsigned i=1;i<WINDOWS;i++)
        ASSERT(sys_wait(clients[i],&status)==clients[i] && status==128+SIGHUP);
    ASSERT(sys_close(in)==0 && sys_close(fb)==0);
    fb=sys_open("/dev/fb0",O_WRONLY); in=sys_open("/dev/input0",O_RDONLY);
    ASSERT(fb>=0 && in>=0); ASSERT(sys_close(in)==0 && sys_close(fb)==0);
    note("scoped group termination, server teardown and direct fallback OK\nPASS\n");
    sys_close(journal);sys_exit(0);
}
