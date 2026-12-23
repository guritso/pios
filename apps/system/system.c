#define CLI_VERSION "2.1.0"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/keys.h"
#include "pios/input.h"
#include "pios/clock.h"
#include "pios/light.h"
#include "pios/service.h"
#include "../../drivers/video/font.h"
#include "system-small-font.h"

PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { W=160, H=128, VIEW_ROWS=4 };
enum page {
    HOME, ABOUT, BT, BATTERY, MEMORY, STORAGE, LIGHTS, RTC, NETWORK,
    SERVICES, LOGS, POWER, BT_SAVED, BT_FIND, BT_LINK, BT_PEER,
    BT_DIAG, BT_DETAIL, SERVICE_DETAIL, SERVICE_STATUS_DETAIL, LIGHT_TIMEOUT
};
enum action {
    NONE, BT_OFF, BT_DISCONNECT, BT_PAIR, BT_CONNECT, BT_FORGET,
    BT_FORGET_TARGET, SERVICE_STOP_IT, SERVICE_RESTART_IT, POWER_OFF
};
enum { SERVICE_UNKNOWN=-1, SERVICE_INACTIVE, SERVICE_ACTIVE,
       SERVICE_TRANSITION, SERVICE_FAILED };

static uint16_t pixels[H][W],base,panel,border,ink,muted,accent,highlight,good,warn;
static int theme,fb=-1,input=-1,running=1,page,home_focus,home_top;
static int focus,top,confirm,confirm_choice,peer_saved,peer_origin,peer_focus,peer_top;
static int diag_focus,diag_op,service_focus,service_top;
static unsigned last_refresh,scan_request,last_clock,clock_ticket;
static char data[1024],status[256],svc_status[256],selected[256],notice[64];
static char service_name[64],service_state[24];
static int bt_state=SERVICE_UNKNOWN,brightness=-1,keylight=-1,clock_ok,clock_edit;
static int idle_dim=-1,idle_off=-1;
static unsigned draft_dim,draft_off;
static struct pios_calendar calendar,draft;
static unsigned log_first,log_count,log_index;
static unsigned ram[3],swap[5],ram_ok,swap_ok;

struct peer {
    unsigned index,id;
    int saved,selected;
    char mac[18],name[76],signal[22];
};
static struct peer current_peer;

struct section { const char *title,*sub; int page; };
static const struct section sections[]={
    {"About","Device and software",ABOUT},{"Bluetooth","Wireless devices",BT},
    {"Battery","Power and voltage",BATTERY},{"Memory","RAM and swap",MEMORY},
    {"Storage","Volumes and free space",STORAGE},{"Display","Backlight and keypad",LIGHTS},
    {"Date & time","Local clock",RTC},{"Network","PAN connection",NETWORK},
    {"Services","Running system services",SERVICES},{"Logs","Kernel events",LOGS},
    {"Power","Shut down safely",POWER}
};
enum { SECTIONS=sizeof sections/sizeof *sections };
static const char *const diagnostic[]={"Link details","Traffic counters","Radio","CM4","Registers","Hardware registers"};
static const unsigned diag_codes[]={BT_OP_STATUS,BT_OP_STATS,BT_OP_RADIO,BT_OP_CM4,BT_OP_REGS,BT_OP_HWREGS};

static void rect(int x,int y,int w,int h,uint16_t c)
{
    for(int j=y;j<y+h;j++)if(j>=0&&j<H)
        for(int i=x;i<x+w;i++)if(i>=0&&i<W)pixels[j][i]=c;
}
static void line(int x,int y,int xx,int yy,uint16_t c)
{
    int dx=xx>x?xx-x:x-xx,sx=x<xx?1:-1;
    int dy=yy>y?y-yy:yy-y,sy=y<yy?1:-1,e=dx+dy;
    for(;;){rect(x,y,1,1,c);if(x==xx&&y==yy)break;int e2=2*e;if(e2>=dy){e+=dy;x+=sx;}if(e2<=dx){e+=dx;y+=sy;}}
}
static void rounded(int x,int y,int w,int h,uint16_t c)
{
    rect(x+2,y,w-4,h,c);rect(x,y+2,w,h-4,c);
    rect(x+1,y+1,1,1,c);rect(x+w-2,y+1,1,1,c);
    rect(x+1,y+h-2,1,1,c);rect(x+w-2,y+h-2,1,1,c);
}
static uint16_t blend(uint16_t a,uint16_t b,unsigned alpha)
{
    unsigned r=((a>>11)*alpha+(b>>11)*(15-alpha)+7)/15;
    unsigned g=(((a>>5)&63)*alpha+((b>>5)&63)*(15-alpha)+7)/15;
    unsigned bl=((a&31)*alpha+(b&31)*(15-alpha)+7)/15;
    return (uint16_t)((r<<11)|(g<<5)|bl);
}
static void glyph_text(int x,int y,const char *s,uint16_t c,unsigned limit,int small)
{
    unsigned len=text_len(s),cw=small?5:6,chh=small?8:12;
    for(unsigned n=0;*s&&n<limit;n++,s++,x+=(int)cw){
        unsigned ch=(unsigned char)*s;
        if(len>limit&&n+1==limit)ch='~';
        else if(ch<32||ch>126)ch='?';
        const uint8_t *g=small?small_glyphs[ch-32]:glyphs[ch-32];
        for(unsigned j=0;j<chh;j++)for(unsigned i=0;i<cw;i++){
            int yy=y+(int)j,xx=x+(int)i;
            if(yy<0||yy>=H||xx<0||xx>=W)continue;
            unsigned a=g[j*3+i/2];a=i&1?a&15:a>>4;
            if(a)pixels[yy][xx]=blend(c,pixels[yy][xx],a);
        }
    }
}
static void label(int x,int y,const char *s,uint16_t c,unsigned n){glyph_text(x,y,s,c,n,0);}
static void small(int x,int y,const char *s,uint16_t c,unsigned n){glyph_text(x,y,s,c,n,1);}
static void palette(void)
{
    if(theme){base=0xe75d;panel=0xffff;border=0xc638;ink=0x18c4;muted=0x5aeb;accent=0x046e;highlight=0xbe7d;good=0x0589;warn=0xb280;}
    else {base=0x0844;panel=0x1929;border=0x32ac;ink=0xef7e;muted=0x9db6;accent=0x5e9c;highlight=0x234d;good=0x6e6b;warn=0xfca6;}
}
static void icon(int x,int y,int kind,uint16_t c)
{
    if(kind==ABOUT){rect(x+1,y+1,12,10,c);rect(x+2,y+2,10,8,panel);rect(x+6,y+3,2,6,c);rect(x+6,y+1,2,1,c);}
    else if(kind==BT){line(x+6,y,x+6,y+14,c);line(x+6,y,x+11,y+4,c);line(x+11,y+4,x+2,y+11,c);line(x+6,y+14,x+11,y+10,c);line(x+11,y+10,x+2,y+3,c);}
    else if(kind==BATTERY){rect(x,y+3,13,8,c);rect(x+13,y+5,2,4,c);rect(x+1,y+4,11,6,panel);rect(x+2,y+5,7,4,c);}
    else if(kind==MEMORY){rect(x+2,y+2,11,10,c);rect(x+4,y+4,7,6,panel);for(int i=0;i<3;i++){rect(x,y+3+3*i,2,1,c);rect(x+13,y+3+3*i,2,1,c);}}
    else if(kind==STORAGE){rect(x+1,y+2,13,11,c);rect(x+2,y+3,11,5,panel);rect(x+3,y+10,2,1,panel);rect(x+6,y+10,5,1,panel);}
    else if(kind==LIGHTS){rect(x+4,y+4,7,7,c);rect(x+6,y,2,3,c);rect(x+6,y+12,2,3,c);rect(x,y+6,3,2,c);rect(x+12,y+6,3,2,c);line(x+1,y+1,x+3,y+3,c);line(x+11,y+11,x+13,y+13,c);}
    else if(kind==RTC){rounded(x,y,15,15,c);rounded(x+1,y+1,13,13,panel);line(x+7,y+3,x+7,y+7,c);line(x+7,y+7,x+11,y+9,c);}
    else if(kind==NETWORK){rect(x+1,y+1,4,4,c);rect(x+10,y+1,4,4,c);rect(x+5,y+11,5,4,c);line(x+3,y+5,x+7,y+9,c);line(x+12,y+5,x+7,y+9,c);rect(x+7,y+9,1,2,c);}
    else if(kind==SERVICES){for(int i=0;i<3;i++){rect(x,y+2+4*i,3,2,c);rect(x+5,y+2+4*i,9,2,c);}}
    else if(kind==LOGS){rect(x+2,y,11,15,c);for(int i=0;i<3;i++)rect(x+4,y+3+3*i,7,1,panel);}
    else if(kind==POWER){line(x+3,y+3,x+1,y+7,c);line(x+1,y+7,x+4,y+13,c);line(x+4,y+13,x+10,y+13,c);line(x+10,y+13,x+13,y+7,c);line(x+13,y+7,x+11,y+3,c);rect(x+6,y,2,8,c);}
    else {rect(x+3,y+3,9,9,c);rect(x+5,y+5,5,5,panel);}
}
/* The freestanding runtime implements quotient-only division. */
extern unsigned __aeabi_uidiv(unsigned, unsigned);
static unsigned remainder(unsigned n,unsigned d){return n-__aeabi_uidiv(n,d)*d;}
static void value_copy(void *dst,const void *src,unsigned n){
    volatile unsigned char *d=dst;const volatile unsigned char *s=src;
    while(n--)*d++=*s++;
}
static int starts(const char *s,const char *p){while(*p)if(*s++!=*p++)return 0;return 1;}
static int contains(const char *s,const char *p){for(;*s;s++)if(starts(s,p))return 1;return !*p;}
static void slice(char *out,unsigned cap,const char *a,const char *b)
{
    unsigned n=0;while(a!=b&&*a&&n+1<cap)out[n++]=*a++;out[n]=0;
}
static const char *endline(const char *s){while(*s&&*s!='\n')s++;return s;}
static const char *skip_space(const char *s){while(*s==' ')s++;return s;}
static const char *number(const char *s,unsigned *out)
{
    s=skip_space(s);if(*s<'0'||*s>'9')return 0;
    unsigned n=0;
    while(*s>='0'&&*s<='9'){unsigned d=(unsigned)(*s++-'0');if(n>(0xffffffffu-d)/10u)return 0;n=n*10+d;}
    *out=n;return s;
}
static int fields(const char *s,const char *prefix,unsigned *out,unsigned count)
{
    if(!starts(s,prefix))return 0;s+=text_len(prefix);
    for(unsigned i=0;i<count;i++){s=number(s,out+i);if(!s)return 0;}
    return *s==0||*s==' '||*s=='\n';
}
static int value_for(const char *s,const char *key)
{
    unsigned n;unsigned l=text_len(key);
    for(;*s;s=*endline(s)?endline(s)+1:endline(s)){
        if(starts(s,key)&&s[l]=='='){const char *p=number(s+l+1,&n);return p&&(!*p||*p=='\n')&&n<=0x7fffffffu?(int)n:-1;}
    }
    return -1;
}
static void find_value(char *out,unsigned cap,const char *s,const char *key)
{
    unsigned n=text_len(key);out[0]=0;
    for(;*s;s=*endline(s)?endline(s)+1:endline(s))if(starts(s,key)&&s[n]=='='){slice(out,cap,s+n+1,endline(s+n+1));return;}
}
static void named_value(char *out,unsigned cap,const char *prefix,int v,const char *suffix)
{
    unsigned n=0;out[0]=0;append_text(out,&n,cap,prefix);
    if(v<0)append_text(out,&n,cap,"Unknown");else{append_uint(out,&n,cap,(unsigned)v);append_text(out,&n,cap,suffix);}
}
static void format_number(char *out,unsigned cap,unsigned n,const char *unit)
{
    unsigned p=0;out[0]=0;append_uint(out,&p,cap,n);append_text(out,&p,cap,unit);
}
static void pair_value(char *out,unsigned cap,unsigned used,unsigned cap_units,const char *unit)
{
    unsigned n=0;out[0]=0;append_uint(out,&n,cap,used);append_char(out,&n,cap,'/');append_uint(out,&n,cap,cap_units);append_text(out,&n,cap,unit);
}
static int read_text(const char *path,char *out,unsigned cap)
{
    out[0]=0;int fd=sys_open(path,O_RDONLY);if(fd<0)return fd;
    unsigned n=0;int r=0;while(n+1<cap&&(r=sys_read(fd,out+n,cap-1-n))>0)n+=(unsigned)r;
    sys_close(fd);out[n]=0;return r<0?r:(int)n;
}
static void notice_set(int rc,const char *ok)
{
    if(rc>=0){copy_str(notice,ok);return;}
    if(rc==-EPERM_||rc==-EACCES_)copy_str(notice,"Local console required");
    else if(rc==-ENOSYS_||rc==-ENODEV_)copy_str(notice,"Unavailable");
    else if(rc==-EBUSY_)copy_str(notice,"Busy; disconnect first");
    else if(rc==-ENOENT_)copy_str(notice,"No device or entry");
    else if(rc==-ENETDOWN_)copy_str(notice,"Bluetooth is off");
    else if(rc==-EINVAL_)copy_str(notice,"Invalid or unsupported");
    else{unsigned n=0;notice[0]=0;append_text(notice,&n,sizeof notice,"Error ");append_uint(notice,&n,sizeof notice,(unsigned)-rc);}
}
static int bt_call(unsigned op,unsigned index,char *out,unsigned cap)
{
    out[0]=0;return svc4(SYS_BT,op,(uintptr_t)out,cap,index);
}
static int svc_call(unsigned op,const char *name,char *out,unsigned cap)
{
    out[0]=0;return svc4(SYS_SERVICE,op,(uintptr_t)name,(uintptr_t)out,cap);
}
static int svc_at(unsigned ordinal,char *out,unsigned cap)
{
    out[0]=0;return svc4(SYS_SERVICE,SERVICE_LIST_ENTRY,ordinal,(uintptr_t)out,cap);
}
static unsigned percent(unsigned used,unsigned total)
{
    if(!total)return 0;if(used>=total)return 100;
    while(total>0x00ffffffu){used>>=1;total>>=1;}
    return used*100u/total;
}
static void bar(int x,int y,int w,int h,unsigned value,unsigned cap,uint16_t color)
{
    rounded(x,y,w,h,border);rounded(x+1,y+1,w-2,h-2,panel);
    if(cap){int fill=(int)(percent(value,cap)*(unsigned)(w-4)/100u);if(fill)rect(x+2,y+2,fill,h-4,color);}
}
static void header(const char *name,const char *summary)
{
    rect(0,0,W,H,base);rect(0,0,W,17,panel);rect(0,16,W,1,border);
    rect(5,4,3,9,accent);label(11,2,name,ink,26);
    if(summary&&*summary)small(5,19,summary,muted,30);
}
static void footer(const char *hint)
{
    rect(0,115,W,13,panel);rect(0,115,W,1,border);
    small(5,118,notice[0]?notice:hint,notice[0]?accent:muted,30);
}
static void menu_row(int y,const char *title,const char *sub,int is_selected,int sym)
{
    rounded(3,y,151,22,is_selected?accent:border);
    rounded(4,y+1,149,20,is_selected?highlight:panel);
    if(sym){icon(8,y+4,sym,is_selected?accent:muted);label(28,y+1,title,ink,19);small(28,y+12,sub,muted,24);}
    else {label(8,y+1,title,ink,23);small(8,y+12,sub,muted,28);}
    line(146,y+8,149,y+11,is_selected?accent:muted);line(149,y+11,146,y+14,is_selected?accent:muted);
}
static void scroll_mark(int y,int h,unsigned offset,unsigned visible,unsigned total)
{
    if(total<=visible)return;rect(157,y,2,h,border);
    unsigned size=(unsigned)h*visible/total;if(size<3)size=3;
    unsigned start=(unsigned)(h-(int)size)*offset/(total-visible);
    rect(157,y+(int)start,2,(int)size,accent);
}
static void row_position(int *position,int *start,int total,int visible,int dir)
{
    if(dir<0&&*position>0)(*position)--;
    if(dir>0&&*position+1<total)(*position)++;
    if(*position>=total)*position=total?total-1:0;
    if(*position<*start)*start=*position;
    if(*position>=*start+visible)*start=*position-visible+1;
}
static void simple_row(int y,const char *s,int sel)
{
    rounded(4,y,152,16,sel?accent:border);rounded(5,y+1,150,14,sel?highlight:panel);
    label(9,y+2,s,ink,23);
}
static void metric(int y,const char *name,const char *value,uint16_t c)
{
    small(8,y,name,muted,16);label(8,y+9,value,c,24);
}
static void text_view(const char *text,int y,int max_rows,int offset)
{
    unsigned i=0;int ln=0,visible=0;char word[25];
    while(text[i]&&visible<max_rows){
        unsigned n=0;while(text[i]&&text[i]!='\n'&&n<24)word[n++]=text[i++];
        if(text[i]=='\n')i++;word[n]=0;
        if(ln++<offset)continue;
        label(7,y+visible*13,word,ink,24);visible++;
    }
    if(text[i])rect(157,y+max_rows*13-5,2,5,accent);
}
static int line_count(const char *s)
{
    int lines=0;while(*s){unsigned n=0;while(*s&&*s!='\n'&&n<24){s++;n++;}if(*s=='\n')s++;lines++;}return lines;
}
static void human_duration(char *out,unsigned cap,unsigned ms)
{
    unsigned s=ms/1000,n=0;out[0]=0;unsigned d=s/86400u,h=remainder(s/3600u,24),m=remainder(s/60u,60);
    if(d){append_uint(out,&n,cap,d);append_text(out,&n,cap,"d ");}
    if(h||d){append_uint(out,&n,cap,h);append_text(out,&n,cap,"h ");}
    if(m||h||d){append_uint(out,&n,cap,m);append_text(out,&n,cap,"m ");}
    append_uint(out,&n,cap,remainder(s,60));append_char(out,&n,cap,'s');
}
static void disk_size(char *out,unsigned cap,unsigned sectors)
{
    unsigned n=0,one=2,shift=1;const char *unit="KiB";
    if(!sectors){copy_str(out,"0 B");return;}
    if(sectors==1){copy_str(out,"512 B");return;}
    if(sectors>=2097152u){one=2097152u;shift=21;unit="GiB";}else if(sectors>=2048u){one=2048u;shift=11;unit="MiB";}
    unsigned whole=sectors>>shift,frac=percent(sectors&(one-1),one)/10;
    out[0]=0;append_uint(out,&n,cap,whole);
    if(frac){append_char(out,&n,cap,'.');append_char(out,&n,cap,(char)('0'+frac));}
    append_char(out,&n,cap,' ');append_text(out,&n,cap,unit);
}

static void bt_refresh(void)
{
    if(bt_call(BT_OP_STATUS,0,status,sizeof status)<0)copy_str(status,"Bluetooth unavailable");
    if(svc_call(SERVICE_STATUS,"bluetooth",svc_status,sizeof svc_status)<0)bt_state=SERVICE_UNKNOWN;
    else if(contains(svc_status," inactive"))bt_state=SERVICE_INACTIVE;
    else if(contains(svc_status," active"))bt_state=SERVICE_ACTIVE;
    else if(contains(svc_status," failed"))bt_state=SERVICE_FAILED;
    else if(contains(svc_status,"starting")||contains(svc_status,"stopping"))bt_state=SERVICE_TRANSITION;
    else bt_state=SERVICE_UNKNOWN;
    if(bt_call(BT_OP_PAIRED,0,selected,sizeof selected)<0)copy_str(selected,"No selected device");
}
static const char *bt_summary(void)
{
    if(bt_state==SERVICE_ACTIVE)return "On";
    if(bt_state==SERVICE_INACTIVE)return "Off";
    if(bt_state==SERVICE_TRANSITION)return "Transition";
    if(bt_state==SERVICE_FAILED)return "Failed";
    return "Unavailable";
}
static int scan_active(void)
{
    return starts(status,"Scan ")||(scan_request&&last_refresh-scan_request<1500u);
}
static int peer_read(int saved,unsigned ordinal,struct peer *p)
{
    char buf[256];int rc=bt_call(saved?BT_OP_PAIRED:BT_OP_LIST,ordinal,buf,sizeof buf);
    if(rc<0)return rc;const char *s=buf;
    if(saved&&*s=='P')s++;else if(saved)return -EINVAL_;
    unsigned id=0;s=number(s,&id);if(!s||*s!=' '||!id)return -EINVAL_;
    s=skip_space(s);const char *mac=s;while(*s&&*s!=' '&&*s!='\n')s++;
    if(s-mac!=17)return -EINVAL_;
    p->index=ordinal;p->id=id;p->saved=saved;p->selected=0;p->name[0]=0;p->signal[0]=0;slice(p->mac,sizeof p->mac,mac,s);
    s=skip_space(s);
    if(*s=='*'){p->selected=1;s=skip_space(s+1);}
    const char *tail=s;
    for(;*tail;tail++)if(starts(tail," dBm")&&(s[0]=='-'||(s[0]>='0'&&s[0]<='9'))){
        slice(p->signal,sizeof p->signal,s,tail+4);s=skip_space(tail+4);break;
    }
    if(!saved&&*s)slice(p->name,sizeof p->name,s,endline(s));
    return 0;
}
static unsigned peer_count(int saved)
{
    struct peer p;unsigned n=0;
    while(peer_read(saved,n+1,&p)==0)n++;
    return n;
}
static int peer_revalidate(void)
{
    struct peer p;
    for(unsigned i=1;peer_read(current_peer.saved,i,&p)==0;i++)
        if(p.id==current_peer.id&&str_eq(p.mac,current_peer.mac)){value_copy(&current_peer,&p,sizeof p);return 1;}
    return 0;
}
static void bt_act(unsigned op,unsigned id,const char *done)
{
    char reply[256];int rc=bt_call(op,id,reply,sizeof reply);
    notice_set(rc,done);bt_refresh();
}
static void service_refresh(void)
{
    if(svc_call(SERVICE_STATUS,service_name,svc_status,sizeof svc_status)<0)copy_str(svc_status,"Unavailable");
    char buf[256];service_state[0]=0;
    for(unsigned i=0;svc_at(i,buf,sizeof buf)>0;i++){
        char *p=buf;while(*p&&*p!=' ')p++;
        char name[64];slice(name,sizeof name,buf,p);
        if(str_eq(name,service_name)){slice(service_state,sizeof service_state,skip_space(p),endline(p));break;}
    }
}
static unsigned service_count(void)
{
    char buf[256];unsigned n=0;while(svc_at(n,buf,sizeof buf)>0)n++;return n;
}
static void log_snapshot(int reset)
{
    char b[80];b[0]=0;
    int rc=svc3(SYS_KLOG,(uintptr_t)"@snapshot",(uintptr_t)b,sizeof b);
    unsigned pair[2];if(rc<0||!fields(b,"",pair,2)){log_count=0;copy_str(data,"Logs unavailable");return;}
    log_first=pair[0];log_count=pair[1];
    if(reset||log_index>=log_count)log_index=log_count?log_count-1:0;
}
static void log_current(void)
{
    if(!log_count){copy_str(data,"No events recorded");return;}
    char arg[32];unsigned n=0;arg[0]=0;
    append_text(arg,&n,sizeof arg,"@record:");append_uint(arg,&n,sizeof arg,log_first+log_index);
    if(svc3(SYS_KLOG,(uintptr_t)arg,(uintptr_t)data,sizeof data)<0){
        log_snapshot(1);copy_str(data,"Log changed. Refresh.");
    }
}
static void rtc_refresh(void)
{
    if(clock_ticket){
        int rc=svc3(SYS_CLOCK,PIOS_CLOCK_POLL,clock_ticket,0);
        if(rc==-EAGAIN_)return;
        clock_ticket=0;notice_set(rc,"Clock saved");
    }
    int rc=svc3(SYS_CLOCK,PIOS_CLOCK_READ,(uintptr_t)&calendar,sizeof calendar);clock_ok=rc==0;
}
static void load_info(int force)
{
    if(page==BT||page==BT_SAVED||page==BT_FIND||page==BT_LINK||page==BT_PEER||page==BT_DIAG||page==BT_DETAIL){
        bt_refresh();
        if(page==BT_DETAIL&&bt_call((unsigned)diag_op,0,data,sizeof data)<0)copy_str(data,"Diagnostic unavailable");
    }else if(page==ABOUT){
        if(read_text("/proc/version",data,sizeof data)<0)copy_str(data,"PiOS version unavailable");
    }else if(page==BATTERY){
        if(read_text("/proc/battery",data,sizeof data)<0)copy_str(data,"Battery data unavailable");
    }else if(page==MEMORY){
        char b[128];ram_ok=svc3(SYS_RAM,(uintptr_t)b,sizeof b,0)==0&&fields(b,"ram ",ram,3)&&ram[1]<=ram[0];
        swap_ok=svc3(SYS_SWAP,SWAP_OP_STATUS,(uintptr_t)b,sizeof b)==0&&fields(b,"swap ",swap,5);
    }else if(page==STORAGE){
        if(svc3(SYS_DISKS,(uintptr_t)data,sizeof data,0)<0)copy_str(data,"Storage unavailable");
    }else if(page==LIGHTS){
        brightness=svc3(SYS_LIGHT,LIGHT_DISPLAY_READ,0,0);
        keylight=svc3(SYS_LIGHT,LIGHT_KEYPAD_READ,0,0);
        idle_dim=svc3(SYS_LIGHT,LIGHT_IDLE_DIM_READ,0,0);
        idle_off=svc3(SYS_LIGHT,LIGHT_IDLE_OFF_READ,0,0);
    }else if(page==RTC)rtc_refresh();
    else if(page==NETWORK){
        if(read_text("/proc/net",data,sizeof data)<0)copy_str(data,"Network unavailable");
    }else if(page==SERVICE_DETAIL||page==SERVICE_STATUS_DETAIL){service_refresh();if(page==SERVICE_STATUS_DETAIL)copy_str(data,svc_status);}
    else if(page==LOGS&&force){log_snapshot(1);log_current();}
}
static void enter(int p)
{
    page=p;focus=top=0;notice[0]=0;load_info(1);
}
static void open_confirm(int kind)
{
    confirm=kind;confirm_choice=0;
}
static void confirm_action(void)
{
    int rc=-EINVAL_;char reply[256];int act=confirm;confirm=0;
    if(act==POWER_OFF){notice_set(sys_shutdown(),"Shutdown requested");return;}
    if(act==BT_OFF){rc=svc_call(SERVICE_STOP,"bluetooth",reply,sizeof reply);notice_set(rc,"Stop requested");bt_refresh();}
    else if(act==BT_DISCONNECT)bt_act(BT_OP_PAUSE,0,"Disconnect requested");
    else if(act==BT_FORGET_TARGET)bt_act(BT_OP_FORGET,0,"Forget requested");
    else if(act==BT_PAIR||act==BT_CONNECT||act==BT_FORGET){
        if(!peer_revalidate()){copy_str(notice,"Device changed; refresh");return;}
        unsigned op=act==BT_PAIR?BT_OP_PAIR:act==BT_FORGET?BT_OP_SAVED_FORGET:current_peer.saved?BT_OP_SAVED_CONNECT:BT_OP_CONNECT;
        bt_act(op,current_peer.id,act==BT_PAIR?"Pairing requested":act==BT_FORGET?"Forget requested":"Connect requested");
        if(act==BT_FORGET&&notice[0]&&str_eq(notice,"Forget requested")){page=peer_origin;focus=peer_focus;top=peer_top;}
    }else if(act==SERVICE_STOP_IT||act==SERVICE_RESTART_IT){
        rc=svc_call(act==SERVICE_STOP_IT?SERVICE_STOP:SERVICE_RESTART,service_name,reply,sizeof reply);
        notice_set(rc,"Request submitted");service_refresh();
    }
}
static void confirmation(void)
{
    header("Confirm",0);const char *question="Continue?";
    switch(confirm){
        case BT_OFF:question="Turn Bluetooth off?";break;
        case BT_DISCONNECT:question="Disconnect gateway?";break;
        case BT_FORGET:case BT_FORGET_TARGET:question="Forget paired device?";break;
        case BT_PAIR:question="Pair with device?";break;
        case BT_CONNECT:question="Connect to device?";break;
        case SERVICE_STOP_IT:question="Stop service?";break;
        case SERVICE_RESTART_IT:question="Restart service?";break;
        case POWER_OFF:question="Power off device?";break;
    }
    label(8,25,question,ink,24);
    if(confirm==BT_PAIR||confirm==BT_CONNECT||confirm==BT_FORGET)label(8,41,current_peer.mac,muted,24);
    else if(confirm==SERVICE_STOP_IT||confirm==SERVICE_RESTART_IT)label(8,41,service_name,muted,24);
    else small(8,42,"Active sessions may end.",muted,29);
    if(confirm==BT_FORGET||confirm==BT_FORGET_TARGET)small(8,52,"Pair again to reconnect.",warn,30);
    simple_row(70,"Cancel",confirm_choice==0);simple_row(89,"Confirm",confirm_choice==1);
    footer("Cancel is the default");
}
static void home_view(void)
{
    header("System",0);
    for(int i=0;i<VIEW_ROWS&&home_top+i<(int)SECTIONS;i++){
        const struct section *s=&sections[home_top+i];
        menu_row(20+23*i,s->title,s->sub,home_focus==home_top+i,s->page);
    }
    scroll_mark(20,92,(unsigned)home_top,VIEW_ROWS,SECTIONS);
    char hint[36];unsigned n=0;hint[0]=0;append_uint(hint,&n,sizeof hint,(unsigned)home_focus+1);append_char(hint,&n,sizeof hint,'/');append_uint(hint,&n,sizeof hint,SECTIONS);
    footer(hint);
}
static void about_view(void)
{
    char title[28],model[64],up[64];const char *p=data;
    unsigned words=0;while(*p&&*p!='\n'){if(*p==' '&&++words==2)break;p++;}
    slice(title,sizeof title,data,p);slice(model,sizeof model,skip_space(p),endline(p));
    rounded(5,23,150,35,panel);icon(11,28,ABOUT,accent);label(32,25,title,ink,20);
    small(32,40,*model?model:"Operating system",muted,24);
    unsigned ms;char duration[40]="Unknown";if(read_text("/proc/uptime",up,sizeof up)>=0&&number(up,&ms))human_duration(duration,sizeof duration,ms);
    metric(64,"Uptime",duration,accent);
    small(8,91,"System settings",muted,22);label(8,100,"System " CLI_VERSION,ink,24);
    footer("Live uptime");
}
static void battery_view(void)
{
    int present=value_for(data,"present"),ext=value_for(data,"external"),mv=value_for(data,"mV"),pct=value_for(data,"estimated_pct");
    char s[32];int fault=value_for(data,"vbat_ov")==1||value_for(data,"vchg_ov")==1;
    const char *state=present==0?"No battery":present<0?"Battery status unknown":ext==1?"External power":ext==0?"Battery power":"Power source unknown";
    rounded(5,22,150,44,panel);
    named_value(s,sizeof s,"",pct>=0&&pct<=100?pct:-1,"%");
    label(12,26,s,pct>=0?accent:muted,22);small(90,29,"Estimated",muted,11);
    bar(11,42,138,10,pct>=0&&pct<=100?(unsigned)pct:0,pct>=0&&pct<=100?100u:0u,good);
    small(12,54,state,ink,27);
    named_value(s,sizeof s,"",mv," mV");metric(72,"Battery voltage",s,ink);
    if(fault)small(8,101,"Overvoltage indicated",warn,28);
    else {
        char adc[32];find_value(adc,sizeof adc,data,"adc_status");if(*adc&&!str_eq(adc,"ok"))small(8,101,adc,muted,28);
        else small(8,101,"Voltage-based estimate",muted,28);
    }
    footer("Battery snapshot - live");
}
static void memory_view(void)
{
    char s[48];rounded(5,22,150,49,panel);small(11,26,"Usable RAM - used / total",muted,28);
    if(ram_ok){pair_value(s,sizeof s,ram[1],ram[0]," KiB");label(11,36,s,ink,24);bar(11,49,138,8,ram[1],ram[0],accent);format_number(s,sizeof s,ram[2]," KiB free");small(11,60,s,muted,25);}
    else label(11,39,"Unavailable",muted,22);
    if(swap_ok){
        int y=76;if(swap[2]){pair_value(s,sizeof s,swap[1],swap[2]," KiB");small(8,y,"RAM swap",muted,16);label(63,y-1,s,ink,15);y+=17;}
        if(swap[4]){pair_value(s,sizeof s,swap[3],swap[4]," KiB");small(8,y,"SD swap",muted,16);label(63,y-1,s,ink,15);}
        if(!swap[2]&&!swap[4])label(8,84,"Swap disabled",muted,24);
    }else label(8,84,"Swap unavailable",muted,24);
    footer("Real kernel memory");
}
static unsigned disk_rows(void)
{
    if(!starts(data,"FS "))return 0;unsigned n=0;for(const char *s=endline(data);*s;s=endline(s+1))n++;return n;
}
static void storage_view(void)
{
    unsigned vals[2];
    if(starts(data,"SD scan ")){
        const char *s=number(data+8,vals);if(s&&*s=='/'&&number(s+1,vals+1)){
            char text[24];format_number(text,sizeof text,percent(vals[0],vals[1]),"%");metric(28,"Scanning microSD",text,accent);
            bar(8,65,144,12,vals[0],vals[1],accent);small(8,91,"Counting free clusters",muted,28);footer("Updates automatically");return;
        }
    }
    if(!starts(data,"FS ")){label(8,38,data,muted,24);footer("Storage unavailable");return;}
    const char *p=endline(data);if(*p)p++;
    unsigned shown=0,total=disk_rows(),index=0;
    while(*p&&shown<3){
        const char *e=endline(p),*sep=p;while(sep!=e&&*sep!=' ')sep++;
        if(index++>=(unsigned)top){unsigned v[3];char name[32],sz[26],fr[26];slice(name,sizeof name,p,sep);
            if(str_eq(name,"/sd"))copy_str(name,"microSD");else if(str_eq(name,"/tmp"))copy_str(name,"Temporary RAM");else if(str_eq(name,"/internal"))copy_str(name,"Internal");else if(str_eq(name,"/stock"))copy_str(name,"Stock (read only)");
            int y=21+(int)shown*30;rounded(4,y,152,28,panel);small(8,y+3,name,ink,28);
            if(fields(sep,"",v,3)){
                disk_size(sz,sizeof sz,v[0]);disk_size(fr,sizeof fr,v[2]);
                char summary[48];unsigned n=0;summary[0]=0;append_text(summary,&n,sizeof summary,fr);append_text(summary,&n,sizeof summary," free / ");append_text(summary,&n,sizeof summary,sz);
                small(8,y+12,summary,muted,30);bar(8,y+22,144,5,v[1],v[0],accent);
            }else{slice(sz,sizeof sz,skip_space(sep),e);small(8,y+14,*sz?sz:"Unavailable",warn,28);}
            shown++;
        }
        p=*e?e+1:e;
    }
    scroll_mark(21,90,(unsigned)top,3,total);footer("Mounted volumes");
}
static void time_label(char *text,unsigned cap,int seconds)
{
    if(seconds<0){copy_str(text,"Unavailable");return;}
    if(!seconds){copy_str(text,"Never");return;}
    unsigned n=0,v=(unsigned)seconds;text[0]=0;
    unsigned h=__aeabi_uidiv(v,3600);v-=h*3600;
    unsigned m=__aeabi_uidiv(v,60);v-=m*60;
    if(h){append_uint(text,&n,cap,h);append_text(text,&n,cap,"h");}
    if(m){if(n)append_char(text,&n,cap,' ');append_uint(text,&n,cap,m);append_char(text,&n,cap,'m');}
    if(v){if(n)append_char(text,&n,cap,' ');append_uint(text,&n,cap,v);append_char(text,&n,cap,'s');}
}
static void slider(int y,const char *name,int v,unsigned max,int sel,const char *unit)
{
    char s[30];rounded(4,y,152,28,sel?accent:border);rounded(5,y+1,150,26,sel?highlight:panel);
    small(10,y+4,name,ink,21);named_value(s,sizeof s,"",v,unit);
    if(v<0)small(99,y+4,"Unknown",muted,10);else label(111,y+2,s,accent,7);
    bar(10,y+18,140,7,v>=0?(unsigned)v:0,v>=0?max:0,accent);
}
static void lights_view(void)
{
    slider(21,"Display backlight",brightness,100,focus==0,"%");
    slider(51,"Keypad illumination",keylight,KEYLIGHT_STOCK_LEVEL,focus==1,"");
    char sub[64],t[25];unsigned n=0;sub[0]=0;
    if(idle_dim<0||idle_off<0)copy_str(sub,"Kernel support unavailable");
    else {
        append_text(sub,&n,sizeof sub,"Dim ");time_label(t,sizeof t,idle_dim);append_text(sub,&n,sizeof sub,t);
        append_text(sub,&n,sizeof sub," / Off ");time_label(t,sizeof t,idle_off);append_text(sub,&n,sizeof sub,t);
    }
    menu_row(83,"Screen timeout",sub,focus==2,0);
    footer("4/6 adjust - OK opens");
}
static void timeout_row(int y,const char *title,const char *sub,unsigned seconds,int sel)
{
    char t[30];time_label(t,sizeof t,(int)seconds);
    rounded(4,y,152,28,sel?accent:border);rounded(5,y+1,150,26,sel?highlight:panel);
    label(8,y+2,title,ink,22);small(8,y+15,sub,muted,16);
    int x=149-(int)text_len(t)*5;if(x<80)x=80;small(x,y+15,t,accent,14);
}
static void timeout_view(void)
{
    if(idle_dim<0||idle_off<0){
        label(8,33,"Timeout unavailable",muted,24);small(8,52,"Update PiOS kernel.",muted,28);
        footer("No settings changed");return;
    }
    timeout_row(21,"Dim at half brightness","Idle elapsed",draft_dim,focus==0);
    timeout_row(52,"Turn screen off","Idle elapsed",draft_off,focus==1);
    simple_row(91,"Save timeout policy",focus==2);
    footer("4/6 adjust - Back cancels");
}
static unsigned time_step(unsigned current,int direction)
{
    /* Human-friendly choices in the UI; the generic ABI and config file
       retain any valid caller-supplied timeout without rounding. */
    static const unsigned choices[]={0,15,30,60,120,300,600,900,1800,3600,7200,14400,28800};
    unsigned n=sizeof choices/sizeof *choices;
    if(direction>0){
        for(unsigned i=0;i<n;i++)if(choices[i]>current)return choices[i];
        return 0;
    }
    for(unsigned i=n;i>0;i--)if(choices[i-1]<current)return choices[i-1];
    return choices[n-1];
}
static void fmt_two(char *s,unsigned v){s[0]=(char)('0'+remainder(v/10,10));s[1]=(char)('0'+remainder(v,10));s[2]=0;}
static void fmt_year(char *s,unsigned v){s[0]=(char)('0'+remainder(v/1000,10));s[1]=(char)('0'+remainder(v/100,10));s[2]=(char)('0'+remainder(v/10,10));s[3]=(char)('0'+remainder(v,10));s[4]=0;}
static int leap(unsigned y){return !remainder(y,4)&&(remainder(y,100)||!remainder(y,400));}
static unsigned days_in(unsigned y,unsigned m){static const unsigned d[]={31,28,31,30,31,30,31,31,30,31,30,31};return m>=1&&m<=12?d[m-1]+(m==2&&leap(y)):31;}
static void rtc_view(void)
{
    if(!clock_ok&&!clock_edit){label(8,35,clock_ticket?"Saving clock...":"RTC unavailable",muted,24);footer("Refresh to read clock");return;}
    const struct pios_calendar *c=clock_edit?&draft:&calendar;
    unsigned v[]={c->year,c->month,c->day,c->hour,c->minute,c->second};
    const char *const names[]={"Year","Month","Day","Hour","Min","Sec"};
    for(int i=0;i<6;i++){
        int x=5+(i-i/3*3)*50,y=25+(i/3)*34;char s[8];if(i==0)fmt_year(s,v[i]);else fmt_two(s,v[i]);
        rounded(x,y,48,31,clock_edit&&focus==i?accent:border);
        rounded(x+1,y+1,46,29,clock_edit&&focus==i?highlight:panel);
        small(x+4,y+4,names[i],muted,8);label(x+4,y+14,s,ink,7);
    }
    simple_row(97,clock_ticket?"Saving...":clock_edit?"Save local time":"Set date and time",!clock_edit||focus==6);
    footer(clock_edit?"Arrows adjust - OK saves":"Device local RTC");
}
static void bt_root(void)
{
    char first[30];slice(first,sizeof first,status,endline(status));
    if(focus>=5)focus=4;
    const char *titles[]={"Bluetooth","Saved devices","Discover devices","Current connection","Diagnostics"};
    const char *subs[]={bt_summary(),"Paired devices",scan_active()?"Scan running":"Search / pair / connect",first,"Link, radio and counters"};
    for(int i=0;i<4&&top+i<5;i++){
        int y=20+23*i,index=top+i;menu_row(y,titles[index],subs[index],focus==index,0);
        if(index==0){
            uint16_t c=bt_state==SERVICE_ACTIVE?good:muted;
            rect(119,y+5,33,13,focus==0?highlight:panel);
            rounded(121,y+6,28,11,c);
            rounded(bt_state==SERVICE_ACTIVE?138:123,y+7,9,9,base);
            if(bt_state==SERVICE_TRANSITION)small(129,y+8,"~",ink,1);
        }
    }
    scroll_mark(20,92,(unsigned)top,4,5);
    footer("OK Open / toggle");
}
static void bt_peers_view(void)
{
    int saved=page==BT_SAVED;unsigned total=peer_count(saved)+(saved?0u:1u);int base_index=saved?0:1;
    row_position(&focus,&top,(int)total,4,0);
    for(int i=0;i<4&&top+i<(int)total;i++){
        int index=top+i,y=20+23*i;
        if(!saved&&index==0){menu_row(y,scan_active()?"Stop discovery":"Start discovery",scan_active()?status:"Disconnect before scanning",focus==index,0);continue;}
        struct peer p;if(peer_read(saved,(unsigned)(index-base_index+1),&p)<0)continue;
        char title[96],sub[64];unsigned n=0;title[0]=0;
        if(p.selected)append_text(title,&n,sizeof title,"* ");
        append_text(title,&n,sizeof title,*p.name?p.name:p.mac);
        n=0;sub[0]=0;if(*p.name)append_text(sub,&n,sizeof sub,p.mac);
        if(*p.signal){if(n)append_char(sub,&n,sizeof sub,' ');append_text(sub,&n,sizeof sub,p.signal);}
        if(!n)append_text(sub,&n,sizeof sub,p.selected?"Selected device":saved?"Paired device":"Discovered device");
        menu_row(y,title,sub,focus==index,0);
    }
    if(!total)label(8,43,"No saved devices",muted,24);
    else if(!saved&&total==1)small(8,54,scan_active()?"Waiting for results...":"No discovered devices",muted,29);
    scroll_mark(20,92,(unsigned)top,4,total);
    footer(saved?"* current target":scan_active()?"Scanning / updates live":"* current target");
}
static void peer_view(void)
{
    label(8,21,*current_peer.name?current_peer.name:current_peer.mac,accent,24);
    small(8,36,current_peer.mac,muted,29);
    if(*current_peer.signal)small(8,45,current_peer.signal,muted,29);
    if(current_peer.saved){
        simple_row(62,"Connect",focus==0);simple_row(81,"Forget device",focus==1);
    }else{
        simple_row(62,"Pair only",focus==0);simple_row(81,"Connect to PAN",focus==1);
    }
    footer("OK - selected device");
}
static void link_view(void)
{
    char target[30],state[30];slice(target,sizeof target,selected,endline(selected));slice(state,sizeof state,status,endline(status));
    small(8,20,"Target",muted,27);label(8,29,target,ink,24);small(8,43,state,accent,30);
    simple_row(58,"Reconnect / resume",focus==0);simple_row(77,"Disconnect",focus==1);simple_row(96,"Forget current target",focus==2);
    footer("Connection controls");
}
static void diagnostics_view(void)
{
    for(int i=0;i<5&&top+i<6;i++)simple_row(20+18*i,diagnostic[top+i],focus==top+i);
    scroll_mark(20,90,(unsigned)top,5,6);footer("Read-only diagnostics");
}
static void network_view(void)
{
    const char *s=data;char row[30];int y=22;
    if(starts(s,"PAN ")){slice(row,sizeof row,s+4,endline(s));metric(y,"PAN status / IPv4",row,accent);y+=26;s=endline(s);if(*s)s++;}
    while(*s&&y<98){
        const char *e=endline(s);
        if(starts(s,"GW ")){slice(row,sizeof row,s+3,e);metric(y,"Gateway",row,ink);y+=26;}
        else if(starts(s,"MTU ")){slice(row,sizeof row,s+4,e);metric(y,"MTU (bytes)",row,ink);y+=26;}
        else {slice(row,sizeof row,s,e);label(8,y,row,muted,24);y+=14;}
        s=*e?e+1:e;
    }
    footer("Live network state");
}
static void services_view(void)
{
    unsigned total=service_count();row_position(&focus,&top,(int)total,4,0);
    for(int i=0;i<4&&top+i<(int)total;i++){
        char b[256],name[40];if(svc_at((unsigned)(top+i),b,sizeof b)<=0)continue;
        const char *p=b;while(*p&&*p!=' ')p++;slice(name,sizeof name,b,p);
        menu_row(20+23*i,name,skip_space(p),focus==top+i,SERVICES);
    }
    if(!total)label(8,36,"No services available",muted,24);
    scroll_mark(20,92,(unsigned)top,4,total);footer("Manage services");
}
static void service_detail_view(void)
{
    small(8,21,service_state[0]?service_state:"Unknown",accent,28);
    label(8,31,service_name,ink,24);
    simple_row(47,"Start",focus==0);simple_row(64,"Stop",focus==1);simple_row(81,"Restart",focus==2);simple_row(98,"Details",focus==3);
    footer("Changes may end links");
}
static void logs_view(void)
{
    char s[42];unsigned n=0;s[0]=0;
    append_uint(s,&n,sizeof s,log_count?log_index+1:0);append_char(s,&n,sizeof s,'/');append_uint(s,&n,sizeof s,log_count);append_text(s,&n,sizeof s," oldest to newest");
    small(8,21,s,muted,28);text_view(data,34,6,0);
    footer("Up/down event - Green refresh");
}
static const char *page_title(void)
{
    if(page==LIGHT_TIMEOUT)return "Screen timeout";if(page==BT_SAVED)return "Saved devices";if(page==BT_FIND)return "Discover devices";
    if(page==BT_PEER)return current_peer.saved?"Saved device":"Found device";
    if(page==BT_LINK)return "Current connection";if(page==BT_DIAG)return "Diagnostics";
    if(page==BT_DETAIL)return diagnostic[diag_focus];if(page==SERVICE_DETAIL)return "Service";if(page==SERVICE_STATUS_DETAIL)return "Service details";
    for(unsigned i=0;i<SECTIONS;i++)if(sections[i].page==page)return sections[i].title;
    return "System";
}
static void render(void)
{
    if(confirm){confirmation();return;}if(page==HOME){home_view();return;}
    header(page_title(),0);
    switch(page){
        case ABOUT:about_view();break;case BT:bt_root();break;case BATTERY:battery_view();break;
        case MEMORY:memory_view();break;case STORAGE:storage_view();break;case LIGHTS:lights_view();break;case LIGHT_TIMEOUT:timeout_view();break;
        case RTC:rtc_view();break;case NETWORK:network_view();break;case SERVICES:services_view();break;
        case LOGS:logs_view();break;case BT_SAVED:case BT_FIND:bt_peers_view();break;
        case BT_LINK:link_view();break;case BT_PEER:peer_view();break;
        case BT_DIAG:diagnostics_view();break;case BT_DETAIL:text_view(data,22,7,top);footer("Read-only diagnostic");break;
        case SERVICE_DETAIL:service_detail_view();break;case SERVICE_STATUS_DETAIL:text_view(data,22,7,top);footer("Read-only service status");break;
        case POWER:
            rounded(4,25,152,68,panel);icon(12,31,POWER,accent);label(33,31,"Power off",ink,22);
            small(12,49,"Close current sessions",muted,28);small(12,59,"and shut down safely.",muted,28);
            simple_row(79,"Shut down",1);footer("Confirmation required");break;
    }
}
static void back(void)
{
    if(confirm){confirm=0;return;}
    if(page==LIGHT_TIMEOUT){page=LIGHTS;focus=2;top=0;notice[0]=0;load_info(1);return;}
    if(page==RTC&&clock_edit){clock_edit=0;focus=0;return;}
    if(page==BT_PEER){page=peer_origin;focus=peer_focus;top=peer_top;notice[0]=0;load_info(1);return;}
    if(page==BT_DETAIL){page=BT_DIAG;focus=diag_focus;top=diag_focus>=5?diag_focus-4:0;notice[0]=0;return;}
    if(page==BT_SAVED||page==BT_FIND||page==BT_LINK||page==BT_DIAG){
        int old=page;page=BT;focus=old==BT_SAVED?1:old==BT_FIND?2:old==BT_LINK?3:4;top=focus>=4?focus-3:0;notice[0]=0;load_info(1);return;
    }
    if(page==SERVICE_STATUS_DETAIL){page=SERVICE_DETAIL;focus=3;top=0;notice[0]=0;service_refresh();return;}
    if(page==SERVICE_DETAIL){page=SERVICES;focus=service_focus;top=service_top;notice[0]=0;return;}
    if(page==HOME)running=0;else{page=HOME;notice[0]=0;focus=top=0;}
}
static int wrap(int n,int low,int high,int delta)
{
    n+=delta;if(n<low)n=high;if(n>high)n=low;return n;
}
static void rtc_adjust(int delta)
{
    if(focus==0)draft.year=(uint16_t)wrap(draft.year,1,9999,delta);
    if(focus==1)draft.month=(uint8_t)wrap(draft.month,1,12,delta);
    unsigned days=days_in(draft.year,draft.month);
    if(draft.day>days)draft.day=(uint8_t)days;
    if(focus==2)draft.day=(uint8_t)wrap(draft.day,1,(int)days,delta);
    if(focus==3)draft.hour=(uint8_t)wrap(draft.hour,0,23,delta);
    if(focus==4)draft.minute=(uint8_t)wrap(draft.minute,0,59,delta);
    if(focus==5)draft.second=(uint8_t)wrap(draft.second,0,59,delta);
}
static int key(unsigned k)
{
    int up=k==VITA_UP||k=='2',down=k==VITA_DOWN||k=='8',left=k==VITA_LEFT||k=='4',right=k==VITA_RIGHT||k=='6',ok=k==VITA_OK||k=='5',dir=up?-1:down?1:0;
    if(k==VITA_SOFT_RIGHT){back();return 1;}
    if(confirm){
        if(up||left)confirm_choice=0;else if(down||right)confirm_choice=1;
        else if(ok){if(confirm_choice)confirm_action();else confirm=0;}
        return 1;
    }
    if(k==VITA_DIAL){load_info(1);return 1;}
    if(page==HOME){row_position(&home_focus,&home_top,SECTIONS,4,dir);if(ok)enter(sections[home_focus].page);return 1;}
    if(page==BT){
        row_position(&focus,&top,5,4,dir);
        if(ok){
            if(!focus){
                if(bt_state==SERVICE_ACTIVE)open_confirm(BT_OFF);
                else if(bt_state==SERVICE_INACTIVE||bt_state==SERVICE_FAILED){char b[256];notice_set(svc_call(SERVICE_START,"bluetooth",b,sizeof b),"Start requested");bt_refresh();}
                else copy_str(notice,"Bluetooth state unavailable or busy");
            }else enter(focus==1?BT_SAVED:focus==2?BT_FIND:focus==3?BT_LINK:BT_DIAG);
        }
        return 1;
    }
    if(page==BT_SAVED||page==BT_FIND){
        int saved=page==BT_SAVED;unsigned total=peer_count(saved)+(saved?0u:1u);
        row_position(&focus,&top,(int)total,4,dir);
        if(ok){
            if(!saved&&focus==0){
                if(scan_active()){scan_request=0;bt_act(BT_OP_SCAN_STOP,0,"Stop requested");}
                else{char b[256];int r=bt_call(BT_OP_SCAN,0,b,sizeof b);if(r>=0)scan_request=last_refresh?last_refresh:1;notice_set(r,"Scan requested");bt_refresh();}
            }else if(total&&peer_read(saved,(unsigned)(focus+(saved?1:0)),&current_peer)==0){
                peer_saved=saved;current_peer.saved=peer_saved;peer_origin=page;peer_focus=focus;peer_top=top;enter(BT_PEER);
            }
        }
        return 1;
    }
    if(page==BT_PEER){row_position(&focus,&top,2,2,dir);if(ok)open_confirm(current_peer.saved?(focus?BT_FORGET:BT_CONNECT):(focus?BT_CONNECT:BT_PAIR));return 1;}
    if(page==BT_LINK){row_position(&focus,&top,3,3,dir);if(ok){if(focus==0)bt_act(BT_OP_RECONNECT,0,"Reconnect requested");else open_confirm(focus==1?BT_DISCONNECT:BT_FORGET_TARGET);}return 1;}
    if(page==BT_DIAG){row_position(&focus,&top,6,5,dir);if(ok){diag_focus=focus;diag_op=(int)diag_codes[focus];enter(BT_DETAIL);}return 1;}
    if(page==BT_DETAIL){if(up&&top)top--;if(down&&top+7<line_count(data))top++;if(ok)load_info(1);return 1;}
    if(page==LIGHTS){
        row_position(&focus,&top,3,3,dir);
        if(ok&&focus==2){
            draft_dim=idle_dim>=0?(unsigned)idle_dim:0;draft_off=idle_off>=0?(unsigned)idle_off:0;
            enter(LIGHT_TIMEOUT);return 1;
        }
        if((left||right)&&focus<2){
            int rc;if(!focus){
                int current=svc3(SYS_LIGHT,LIGHT_DISPLAY_READ,0,0);
                if(current<0){notice_set(current,"");return 1;}
                int v=current+(left?-5:5);if(v<1)v=1;if(v>100)v=100;rc=sys_light((unsigned)v);
            }else{
                int v=svc3(SYS_LIGHT,LIGHT_KEYPAD_READ,0,0);
                if(v<0){notice_set(v,"");return 1;}
                v+=left?-1:1;if(v<0)v=0;if(v>KEYLIGHT_STOCK_LEVEL)v=KEYLIGHT_STOCK_LEVEL;rc=svc3(SYS_LIGHT,LIGHT_KEYPAD_WRITE,(unsigned)v,0);
            }
            notice_set(rc,"Applied");load_info(1);
        }
        return 1;
    }
    if(page==LIGHT_TIMEOUT){
        if(idle_dim<0||idle_off<0)return 1;
        row_position(&focus,&top,3,3,dir);
        if(left||right){
            if(focus==0)draft_dim=time_step(draft_dim,left?-1:1);
            if(focus==1)draft_off=time_step(draft_off,left?-1:1);
            notice[0]=0;
        }
        if(ok&&focus==2){
            if(draft_dim&&draft_off&&draft_dim>=draft_off)copy_str(notice,"Dim must precede off");
            else {
                int r=svc3(SYS_LIGHT,LIGHT_IDLE_SET,draft_dim,draft_off);
                if(r>=0){
                    idle_dim=svc3(SYS_LIGHT,LIGHT_IDLE_DIM_READ,0,0);
                    idle_off=svc3(SYS_LIGHT,LIGHT_IDLE_OFF_READ,0,0);
                }
                notice_set(r,"Saved to microSD");
            }
        }
        return 1;
    }
    if(page==RTC){
        if(clock_ticket)return 1;
        if(!clock_edit){if(ok&&clock_ok){value_copy(&draft,&calendar,sizeof draft);clock_edit=1;focus=0;}return 1;}
        if(left&&focus)focus--;if(right&&focus<6)focus++;
        if(up||down)rtc_adjust(up?1:-1);
        if(ok){int rc=svc3(SYS_CLOCK,PIOS_CLOCK_SET,(uintptr_t)&draft,sizeof draft);
            if(rc>0){clock_ticket=(unsigned)rc;clock_edit=0;notice_set(0,"Saving clock...");}
            else notice_set(rc,rc==0?"Saved":"");
        }
        return 1;
    }
    if(page==STORAGE){unsigned total=disk_rows();if(up&&top)top--;if(down&&top+3<(int)total)top++;if(ok)load_info(1);return 1;}
    if(page==SERVICES){
        row_position(&focus,&top,(int)service_count(),4,dir);
        if(ok){char b[256];if(svc_at((unsigned)focus,b,sizeof b)>0){
            const char *p=b;while(*p&&*p!=' ')p++;slice(service_name,sizeof service_name,b,p);
            service_focus=focus;service_top=top;enter(SERVICE_DETAIL);
        }}return 1;
    }
    if(page==SERVICE_DETAIL){
        row_position(&focus,&top,4,4,dir);
        if(ok){if(!focus){char b[256];notice_set(svc_call(SERVICE_START,service_name,b,sizeof b),"Start requested");service_refresh();}
        else if(focus==3)enter(SERVICE_STATUS_DETAIL);else open_confirm(focus==1?SERVICE_STOP_IT:SERVICE_RESTART_IT);}
        return 1;
    }
    if(page==SERVICE_STATUS_DETAIL){if(up&&top)top--;if(down&&top+7<line_count(data))top++;return 1;}
    if(page==LOGS){
        if(up&&log_index){log_index--;log_current();}
        if(down&&log_index+1<log_count){log_index++;log_current();}
        if(ok)load_info(1);return 1;
    }
    if(page==POWER&&ok){open_confirm(POWER_OFF);return 1;}
    if(ok)load_info(1);
    return 1;
}
static int present(void)
{
    render();int r;do{r=svc3(SYS_IOCTL,fb,FBIO_WAIT_WRITABLE,100);}while(r==-ETIMEDOUT_||r==-EAGAIN_);
    if(r<0)return r;r=sys_write(fb,pixels,sizeof pixels);return r==(int)sizeof pixels?0:r<0?r:-EIO_;
}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    env_init(envp);char path[PROC_PATH],t[4];const char *home=getenv("HOME");
    if(home&&text_len(home)+25<sizeof path){
        copy_str(path,home);copy_str(path+text_len(path),"/.config/pios/appearance");
        if(read_text(path,t,sizeof t)==1)theme=t[0]=='1';
    }
    for(int i=1;i<argc;i++){
        if(cli_info("system",argv[i],"system [--light|--dark]",1))sys_exit(0);
        if(str_eq(argv[i],"--light"))theme=1;else if(str_eq(argv[i],"--dark"))theme=0;else sys_exit(2);
    }
    fb=display_open("system");if(fb<0)sys_exit(1);
    input=sys_open("/dev/input0",O_RDONLY);if(input<0){sys_close(fb);sys_exit(1);}
    palette();int rc=present();
    while(rc==0&&running){
        struct input_event e;int n=sys_read(input,&e,sizeof e);if(n!=(int)sizeof e){rc=n<0?n:-EIO_;break;}
        int paint=0;
        if(e.type==INPUT_PRESS){paint=key(e.key);}
        if(clock_ticket&&e.ms-last_clock>=25){last_clock=e.ms;rtc_refresh();if(!clock_ticket&&page==RTC&&!confirm)paint=1;}
        if(!confirm&&page!=HOME&&page!=LOGS&&page!=POWER&&e.ms-last_refresh>=1000){
            last_refresh=e.ms;load_info(0);paint=1;
        }
        if(paint&&running)rc=present();
    }
    sys_close(input);sys_close(fb);sys_exit(rc<0?1:0);
}
