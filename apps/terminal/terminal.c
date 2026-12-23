#define CLI_VERSION "1.3.0"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/keys.h"
#include "pios/input.h"
#include "pios/keymap.h"
#include "vt.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { TAP_MS=KEY_TAP_MS, HOLD_MS=KEY_HOLD_MS, REPEAT_MS=KEY_REPEAT_MS, OUT_QUEUE=256, INPUT_POLL_MS=30 };
static struct vt screen;
static uint16_t pixels[FB_HEIGHT * FB_WIDTH];
static int master=-1, fb=-1, input=-1, light;
static unsigned char outgoing[OUT_QUEUE];
static unsigned out_head, out_used;
static int input_fault, composition_commit;
static unsigned nav, upper, ctrl, held, held_fired, tap_key, tap_pos;
static uint32_t held_since, repeated_at, tap_at;
static char pending;
static unsigned symbol_index;
static int selecting;

static int theme_config(const char *file)
{
    int fd=sys_open(file,O_RDONLY);
    if(fd<0)return -1;
    char line[32];unsigned n=0,overflow=0;int result=-1,r;
    char buf[96];
    while((r=sys_read(fd,buf,sizeof buf))>0){
        for(int i=0;i<r;i++){
            char c=buf[i];
            if(c=='\r')continue;
            if(c=='\n'){
                line[n]=0;
                if(!overflow){
                    if(str_eq(line,"theme=light"))result=1;
                    else if(str_eq(line,"theme=dark"))result=0;
                }
                n=overflow=0;
            }else if(n+1<sizeof line)line[n++]=c;
            else overflow=1;
        }
    }
    line[n]=0;
    if(!overflow){
        if(str_eq(line,"theme=light"))result=1;
        else if(str_eq(line,"theme=dark"))result=0;
    }
    sys_close(fd);return result;
}
static int apply_theme(const char *file,int old)
{
    int n=theme_config(file);
    return n<0?old:n;
}
static void load_theme(int argc,char **argv)
{
    light=apply_theme("/etc/pios/wm.conf",0);
    const char *home=getenv("HOME");char path[PROC_PATH];
    unsigned n=home?text_len(home):0;
    if(n&&n+28<sizeof path){
        copy_str(path,home);copy_str(path+n,"/.config/pios/wm.conf");
        light=apply_theme(path,light);
    }
    /* Session appearance can differ from the persistent desktop file. */
    if(argc==2) light=str_eq(argv[1],"--light");
    light=apply_theme("/etc/pios/terminal.conf",light);
    if(n&&n+28<sizeof path){
        copy_str(path,home);copy_str(path+n,"/.config/pios/terminal.conf");
        light=apply_theme(path,light);
    }
}
static void queue(const char *s,unsigned n)
{
    /* Reserve a complete escape sequence; backpressure pauses input polling. */
    if(n>OUT_QUEUE-out_used){input_fault=1;return;}
    vt_scroll_live(&screen);
    for(unsigned i=0;i<n;i++)outgoing[(out_head+out_used++)%OUT_QUEUE]=(unsigned char)s[i];
}
static void byte(unsigned c){char b=(char)c;queue(&b,1);}
static void seq(const char *s){queue(s,text_len(s));}
static void flush_tap(void)
{
    if(pending){byte((unsigned char)pending);composition_commit=1;}
    pending=0;tap_key=tap_pos=0;
}
static void compose(unsigned k,uint32_t now)
{
    if(tap_key==k&&pending&&now-tap_at<TAP_MS)tap_pos++;
    else {flush_tap();tap_key=k;}
    pending=terminal_tap(upper?TAP_UPPER:TAP_LOWER,(int)k,&tap_pos);
    tap_at=now;
}
static void key_action(unsigned k,int hold,uint32_t now)
{
    if(selecting){
        unsigned n=sizeof terminal_symbols-1;
        if(k==VITA_UP||k==VITA_LEFT||k=='4')symbol_index=symbol_index?symbol_index-1:n-1;
        else if(k==VITA_DOWN||k==VITA_RIGHT||k=='6')symbol_index=symbol_index+1==n?0:symbol_index+1;
        else if(k==VITA_OK||k=='5'){byte((unsigned char)terminal_symbols[symbol_index]);selecting=0;}
        else if(k==VITA_SOFT_RIGHT||k=='*')selecting=0;
        return;
    }
    if(hold){
        flush_tap();
        if(k==VITA_UP||k==VITA_DOWN){
            if(screen.alternate)seq(k==VITA_UP?"\033[A":"\033[B");
            else vt_scroll(&screen,k==VITA_UP?1:-1);
        }else if(k==VITA_SOFT_RIGHT)byte(23);
        else if(k=='*'){selecting=1;symbol_index=0;}
        else if(k>='0'&&k<='9'&&!nav)byte(k);
        return;
    }
    if(k==VITA_SOFT_LEFT){flush_tap();ctrl=!ctrl;return;}
    int c=terminal_ctrl(k,ctrl);
    if(c||ctrl){
        flush_tap();ctrl=0;
        /* Ctrl+Backslash is VQUIT on a real PTY. Word movement must be
         * a conventional modified-arrow sequence, not a control byte. */
        if(c==28)seq("\033[1;5D");
        else if(c==29)seq("\033[1;5C");
        else if(c>0)byte((unsigned)c);
        return;
    }
    if(k=='#'){flush_tap();nav=!nav;return;}
    if(nav){
        switch(k){
        case '1':seq("\033[H");return;
        case '7':seq("\033[F");return;
        case '3':if(screen.alternate)seq("\033[5~");else vt_scroll(&screen,VT_ROWS);return;
        case '9':if(screen.alternate)seq("\033[6~");else vt_scroll(&screen,-VT_ROWS);return;
        case '0':return;
        }
        k=terminal_nav(k);
    }
    if(screen.view){
        if(k==VITA_UP||k==VITA_DOWN){vt_scroll(&screen,k==VITA_UP?1:-1);return;}
        if(k==VITA_OK||k==VITA_SOFT_RIGHT){vt_scroll_live(&screen);return;}
    }
    if(k>='1'&&k<='9'){compose(k,now);return;}
    flush_tap();
    if(k=='0')byte(' ');
    else if(k=='*')upper=!upper;
    else if(k==VITA_SOFT_RIGHT)byte(127);
    else if(k==VITA_OK)byte('\r');
    else if(k==VITA_DIAL)byte('\t');
    else if(k==VITA_UP)seq("\033[A");
    else if(k==VITA_DOWN)seq("\033[B");
    else if(k==VITA_LEFT)seq("\033[D");
    else if(k==VITA_RIGHT)seq("\033[C");
    else if(k>=0x120&&k<=0x17e)byte(k-0x100);
}
static void finish_hold(uint32_t now)
{
    if(held&&!held_fired)key_action(held,now-held_since>=HOLD_MS,now);
    held=held_fired=0;
}
static int defer(unsigned k)
{
    return terminal_defer(k,ctrl,nav,1);
}
static void timer(uint32_t now)
{
    if(pending&&now-tap_at>=TAP_MS&&out_used<OUT_QUEUE-8)flush_tap();
    if(held&&held!=VITA_DIAL&&now-held_since>=HOLD_MS&&
       (!held_fired||((held==VITA_UP||held==VITA_DOWN)&&now-repeated_at>=REPEAT_MS))&&
       out_used<OUT_QUEUE-8){
        key_action(held,1,now);held_fired=1;repeated_at=now;
    }
}
static void event(struct input_event *e)
{
    if(e->type==INPUT_DROPPED){
        held=held_fired=ctrl=tap_key=tap_pos=0;
        pending=0;selecting=0;
    }else if(e->type==INPUT_TEXT){
        if(e->key>=32&&e->key<=126){
            if(held)finish_hold(e->ms);
            flush_tap();ctrl=0;selecting=0;byte(e->key);
        }
    }else if(e->type==INPUT_PRESS||e->type==INPUT_RELEASE){
        unsigned k=e->key;
        if(k==VITA_UNKNOWN)return; /* SOS gestures belong to the seat. */
        if(e->type==INPUT_RELEASE){
            if(held==k)finish_hold(e->ms);
        }else{
            if(held==k)return;
            if(held)finish_hold(e->ms);
            if(defer(k)){held=k;held_since=e->ms;}
            else key_action(k,0,e->ms);
        }
    }
}
static int write_pending(void)
{
    if(!out_used)return 0;
    unsigned chunk=OUT_QUEUE-out_head;
    if(chunk>out_used)chunk=out_used;
    int n=sys_write(master,outgoing+out_head,chunk);
    if(n==-EAGAIN_)return 0;
    if(n<=0)return n?n:-EIO_;
    out_head=(out_head+(unsigned)n)%OUT_QUEUE;
    out_used-=(unsigned)n;
    return 0;
}
static void cleanup(void)
{
    if(input>=0)sys_close(input);
    if(fb>=0)sys_close(fb);
    if(master>=0)sys_close(master);
}
static int run(void)
{
    int result;
    master=sys_open("/dev/ptmx",O_RDWR);
    if(master<0){if(master==-ENOENT_||master==-ENODEV_)err_text("terminal: update PiOS for PTY master support");return master;}
    fb=display_open("terminal");
    if(fb<0)return fb;
    input=sys_open("/dev/input0",O_RDONLY);
    if(input<0)return input;
    result=svc3(SYS_IOCTL,input,INPUTIO_ROUTING,INPUT_ROUTE_HASH|INPUT_ROUTE_INTERRUPT|INPUT_ROUTE_TEXT);
    if(result==-EINVAL_)result=svc3(SYS_IOCTL,input,INPUTIO_ROUTING,INPUT_ROUTE_HASH|INPUT_ROUTE_INTERRUPT);
    if(result<0){err_text("terminal: update PiOS for terminal input support");return result;}
    struct winsize size={VT_ROWS,VT_COLS,FB_WIDTH,FB_HEIGHT};
    result=sys_ioctl(master,PTM_WINSIZE,&size);
    if(result<0)return result;
    int pid=sys_ioctl(master,PTM_START,0);
    if(pid<0)return pid;
    vt_init(&screen,light);
    int shown_chooser=0;char shown_preview=0;
    for(;;){
        unsigned drained=0;
        char buf[512];
        while(drained<2048){
            int n=sys_read(master,buf,sizeof buf);
            if(n==-EAGAIN_)break;
            if(n<=0){
                if(n==0){int status=0;sys_wait(pid,&status);return 0;}
                return n;
            }
            vt_feed(&screen,buf,(unsigned)n);drained+=(unsigned)n;
        }
        unsigned events=0;
        struct input_poll poll;
        while(out_used<OUT_QUEUE-16&&events<16){
            int n=sys_ioctl(input,INPUTIO_POLL,&poll);
            if(n<0)return n;
            /* A press and its release may have waited together behind a
             * compositor frame. Classify by event time, not dequeue time. */
            if(!n){timer(poll.now_ms);break;}
            timer(poll.event.ms);
            event(&poll.event);events++;
        }
        if(input_fault)return -EIO_;
        result=write_pending();
        if(result<0)return result;
        /* Do not publish an intermediate frame with the composition removed
         * but before the slave has had a chance to return its real output.
         * PTM_WAIT wakes immediately on output/input, or at the ordinary
         * input polling deadline for a program that does not echo. */
        if(composition_commit){
            if(out_used){svc3(SYS_SLEEP_MS,8,0,0);continue;}
            composition_commit=0;
            result=svc3(SYS_IOCTL,master,PTM_WAIT,INPUT_POLL_MS);
            if(result<0&&result!=-EAGAIN_)return result;
            continue;
        }
        char preview=selecting?terminal_symbols[symbol_index]:pending;
        if(screen.dirty||preview!=shown_preview||selecting!=shown_chooser){
            vt_render(&screen,pixels);
            vt_preview(&screen,pixels,preview,selecting);
            shown_preview=preview;shown_chooser=selecting;
            result=sys_write(fb,pixels,sizeof pixels);
            if(result<0)return result;
            if(result!=sizeof pixels)return -EIO_;
        }
        /* Avoid a busy loop while no PTY output, keys, or frames are ready. */
        if(out_used)svc3(SYS_SLEEP_MS,8,0,0);
        else if(drained>=2048||events>=16)svc3(SYS_YIELD,0,0,0);
        else {
            unsigned timeout=1000;
            if(pending||held)timeout=INPUT_POLL_MS;
            result=svc3(SYS_IOCTL,master,PTM_WAIT,timeout);
            if(result<0&&result!=-EAGAIN_)return result;
        }
    }
}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    env_init(envp);
    if(argc==2&&cli_info("terminal",argv[1],"terminal [--light|--dark]\nOpen a graphical PTY terminal.",1))sys_exit(0);
    if(argc>2||(argc==2&&!str_eq(argv[1],"--light")&&!str_eq(argv[1],"--dark"))){
        err_text("usage: terminal [--light|--dark]");sys_exit(2);
    }
    load_theme(argc,argv);
    int rc=run();cleanup();
    if(rc<0){put_err(rc);sys_exit(1);}
    sys_exit(0);
}
