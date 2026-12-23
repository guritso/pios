#define CLI_VERSION "2.4.1"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/clock.h"
#include "pios/keys.h"
#include "pios/input.h"
#include "pios/wm.h"
#include "../../drivers/video/font.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { W=160, H=128 };
enum { WM_RED=0x103 }; /* Raw short Red from INPUT_ROUTE_INTERRUPT. */
enum { HOME, SETTINGS, KEYS, WINDOWS };
enum { LEFT, RIGHT, UP, DOWN, OPEN, BACK, MENU, NEXT, SWITCH, ACTIONS };
enum { TERMINAL, FOLDER, GEAR, BRICKS, RING, ROAD, SYSTEM, MONITOR, GENERIC };
struct app { const char *label, *name; uint16_t color; unsigned icon; int available; };
static struct app apps[] = {
    {"Terminal","terminal",0x3dfb,TERMINAL,0}, {"Files","files",0xf5a7,FOLDER,0},
    {"System","system",0x8dbe,SYSTEM,0}, {"Desktop",0,0xbdf7,GEAR,1},
    {"Monitor","monitor",0x66b1,MONITOR,0},
    {"Breakout","breakout",0xf38c,BRICKS,0}, {"Torus","torus",0x65bf,RING,0},
    {"Slalom","slalom",0x87ec,ROAD,0}
};
enum { APP_N=sizeof apps/sizeof apps[0], GRID_N=6 };
struct launcher_entry {
    char name[BIN_NAME+1],label[9];
    uint16_t color;
    unsigned icon;
};
static uint16_t pixels[H][W];
static int fb=-1, input=-1, wm=-1, page, focus, theme, running=1, brightness=-1, transient;
static uint32_t active_pid, active_revision, pending_pid, selected_pid;
static int redraw=1,active_valid;
static uint8_t routed_keys[128]; /* The physical key ABI includes extended and Fn keys. */
static struct launcher_entry visible_apps[GRID_N];
static unsigned app_count, visible_count, home_offset;
static int theme_saved;
static char appearance_path[PROC_PATH];
static int battery=-1, charging, status_error, pan_state=-1;
static char clock_text[6]="--:--";
static uint32_t next_status, next_battery_frame;
static unsigned battery_frame;
static uint8_t keybind[1024];
static uint16_t base, panel, border, ink, muted, accent, highlight;

static void rect(int x,int y,int w,int h,uint16_t c) {
    for(int j=y;j<y+h;j++) if(j>=0&&j<H)
        for(int i=x;i<x+w;i++) if(i>=0&&i<W) pixels[j][i]=c;
}
static void roundbox(int x,int y,int w,int h,uint16_t c) {
    rect(x+2,y,w-4,h,c); rect(x,y+2,w,h-4,c);
    rect(x+1,y+1,1,1,c); rect(x+w-2,y+1,1,1,c);
    rect(x+1,y+h-2,1,1,c); rect(x+w-2,y+h-2,1,1,c);
}
static uint16_t blend(uint16_t a,uint16_t b,unsigned alpha) {
    unsigned r=(((a>>11)*alpha+(b>>11)*(15-alpha)+7)/15);
    unsigned g=((((a>>5)&63)*alpha+((b>>5)&63)*(15-alpha)+7)/15);
    unsigned bl=(((a&31)*alpha+(b&31)*(15-alpha)+7)/15);
    return (uint16_t)((r<<11)|(g<<5)|bl);
}
static void label(int x,int y,const char *s,uint16_t c,int max) {
    for(int n=0;*s&&n<max;n++,s++,x+=6) {
        unsigned ch=(unsigned char)*s;
        if(ch<32||ch>126) ch='?';
        const uint8_t *g=glyphs[ch-32];
        for(int j=0;j<12;j++) if(y+j>=0&&y+j<H)
            for(int i=0;i<6;i++) if(x+i>=0&&x+i<W) {
                unsigned a=g[j*3+i/2]; a=i&1?a&15:a>>4;
                if(a) pixels[y+j][x+i]=blend(c,pixels[y+j][x+i],a);
            }
    }
}
/* Each launcher glyph uses a 24 px canvas and a contrasting silhouette.
 * Pixel primitives keep icon edges crisp on a native 160x128 LCD. */
static void icon(unsigned id,int x,int y,uint16_t c) {
    const uint16_t d=0x18c4, bright=0xffff;
    roundbox(x,y,24,24,c);
    switch(id) {
    case TERMINAL:
        roundbox(x+3,y+5,18,14,d);
        rect(x+6,y+8,2,2,c);rect(x+8,y+10,2,2,c);
        rect(x+6,y+12,2,2,c);rect(x+12,y+13,5,2,c);
        break;
    case FOLDER:
        roundbox(x+3,y+6,18,13,d);roundbox(x+4,y+4,8,5,d);
        roundbox(x+4,y+9,16,9,bright);
        rect(x+5,y+10,14,7,c);break;
    case GEAR:
        for(int j=3;j<=20;j++)for(int i=3;i<=20;i++){
            int dx=i-12,dy=j-12,q=dx*dx+dy*dy;
            if((q>=19&&q<=60)||(((dx>=-2&&dx<=2)||(dy>=-2&&dy<=2))&&q>=60&&q<=81))
                rect(x+i,y+j,1,1,d);
        }
        roundbox(x+10,y+10,4,4,bright);break;
    case BRICKS:
        for(int j=0;j<2;j++)for(int i=0;i<3;i++)rect(x+3+i*6,y+4+j*5,5,4,d);
        rect(x+15,y+14,3,3,bright);roundbox(x+5,y+19,14,3,d);break;
    case RING:
        for(int j=3;j<=20;j++)for(int i=3;i<=20;i++){
            int q=(i-12)*(i-12)+(j-12)*(j-12);
            if(q>=20&&q<=76)rect(x+i,y+j,1,1,j<10?bright:d);
        }
        break;
    case ROAD:
        for(int j=4;j<=20;j++){
            int a=(j-1)/3;rect(x+12-a,y+j,2*a+1,1,d);
            if(j&2)rect(x+12,y+j,1,1,bright);
        }
        break;
    case SYSTEM:
        roundbox(x+6,y+3,12,18,d);
        rect(x+8,y+6,8,11,bright);
        rect(x+9,y+8,6,1,c);rect(x+9,y+11,6,1,c);rect(x+9,y+14,4,1,c);
        rect(x+11,y+19,2,1,bright);break;
    case MONITOR:
        roundbox(x+3,y+5,18,14,d);
        rect(x+5,y+14,3,3,c);rect(x+9,y+11,3,6,c);rect(x+13,y+7,3,10,bright);
        rect(x+17,y+12,2,5,c);rect(x+8,y+20,8,1,d);break;
    default:
        roundbox(x+4,y+4,16,16,d);
        rect(x+7,y+7,4,4,c);rect(x+13,y+7,4,4,c);
        rect(x+7,y+13,4,4,c);rect(x+13,y+13,4,4,c);break;
    }
}
static void palette(void) {
    if(theme){base=0xe75d;panel=0xffff;border=0xc638;ink=0x18c4;muted=0x5aeb;accent=0x046e;highlight=0xbe7d;}
    else {base=0x0844;panel=0x1929;border=0x32ac;ink=0xef7e;muted=0x9db6;accent=0x5e9c;highlight=0x234d;}
}
static int read_text(const char *name,char *dst,unsigned cap) {
    int fd=sys_open(name,O_RDONLY); if(fd<0)return fd;
    unsigned n=0; int r=0;
    while(n+1<cap&&(r=sys_read(fd,dst+n,cap-1-n))>0)n+=(unsigned)r;
    sys_close(fd);dst[n]=0;return r<0?r:(int)n;
}
static int value(const char *s,const char *key) {
    unsigned n=text_len(key);
    while(*s){unsigned i=0;while(i<n&&s[i]==key[i])i++;
        if(i==n&&s[i]=='='){s+=n+1;int v=0;if(*s<'0'||*s>'9')return -1;
            while(*s>='0'&&*s<='9'){v=v*10+*s++-'0';if(v>100)return -1;}return v;}
        while(*s&&*s!='\n')s++;if(*s)s++;
    }return -1;
}
static void status(void) {
    struct pios_calendar c;
    clock_text[0]=clock_text[1]=clock_text[3]=clock_text[4]='-';
    if(svc3(SYS_CLOCK,PIOS_CLOCK_READ,(uintptr_t)&c,sizeof c)==0&&c.hour<24&&c.minute<60){
        unsigned hh=c.hour/10,mm=c.minute/10;
        clock_text[0]='0'+hh;clock_text[1]='0'+c.hour-hh*10;
        clock_text[3]='0'+mm;clock_text[4]='0'+c.minute-mm*10;
    }
    char b[449]; battery=-1;charging=0;
    if(read_text("/proc/battery",b,sizeof b)>0){
        battery=value(b,"estimated_pct");
        /* A ready external supply permits a charging animation; CV_LOW is
         * only a current threshold, not a verified end-of-charge signal. */
        charging=value(b,"present")==1&&value(b,"external")==1&&
                 value(b,"vchg_ready")==1&&value(b,"vbat_ov")==0&&
                 value(b,"vchg_ov")==0;
    }
    if(!charging)battery_frame=0;
    /* PAN reports a gateway line only with an acquired lease. Do not infer
     * Bluetooth radio power or signal strength from the IP status. */
    pan_state=-1;
    if(read_text("/proc/net",b,sizeof b)>0&&b[0]=='P'&&b[1]=='A'&&b[2]=='N'&&b[3]==' '){
        pan_state=0;
        for(unsigned i=4;b[i];i++)if(b[i]=='\n'&&b[i+1]=='G'&&b[i+2]=='W'&&b[i+3]==' '){pan_state=1;break;}
    }
}
static void add_app(const char *name,const char *label_text,uint16_t color,unsigned icon_id) {
    unsigned index=app_count++;
    if(index<home_offset||index-home_offset>=GRID_N)return;
    struct launcher_entry *a=&visible_apps[visible_count++];
    copy_str(a->name,name);
    unsigned n=0;
    while(label_text[n]&&label_text[n]!='\n'&&label_text[n]!='\r'&&n<8){
        a->label[n]=label_text[n];n++;
    }
    a->label[n]=0;
    if(!n){
        while(name[n]&&n<8){a->label[n]=name[n];n++;}
        a->label[n]=0;
    }
    a->color=color;a->icon=icon_id;
}
/* An explicit launcher declaration is necessary for unknown applications:
 * /bin contains both graphical programs and non-interactive commands.
 * Stream declarations into the current page, so the grid size is not a
 * limit on the number of applications. */
static void custom_apps(void) {
    int dir=sys_open("/etc/pios/launcher",O_RDONLY|O_DIRECTORY);
    if(dir<0)return;
    char name[256];int kind;
    while((kind=sys_getdents_full(dir,name,sizeof name))>0){
        unsigned len=text_len(name);
        if(kind==2||!len||len>BIN_NAME)continue;
        char exe[6+BIN_NAME];copy_str(exe,"/bin/");
        int valid=1,known=0;
        for(unsigned i=0;i<len;i++){
            char c=name[i];
            if(c>='A'&&c<='Z')c+='a'-'A';
            if(!((c>='a'&&c<='z')||(i&&((c>='0'&&c<='9')||c=='-')))){valid=0;break;}
            exe[5+i]=c;
        }
        if(!valid)continue;
        exe[5+len]=0;
        for(unsigned i=0;i<APP_N;i++)if(apps[i].name&&str_eq(apps[i].name,exe+5))known=1;
        if(known||str_eq(exe+5,"desktop"))continue;
        int app=sys_open(exe,O_RDONLY);
        if(app<0)continue;
        sys_close(app);
        char declared[sizeof "/etc/pios/launcher/"+BIN_NAME];
        copy_str(declared,"/etc/pios/launcher/");
        copy_str(declared+sizeof "/etc/pios/launcher/"-1,name);
        char title[32];
        if(read_text(declared,title,sizeof title)<0)continue;
        add_app(exe+5,title,0x8dbe,GENERIC);
    }
    sys_close(dir);
}
static void scan_apps(void) {
    for(unsigned i=0;i<APP_N;i++)if(apps[i].name)apps[i].available=0;
    int fd=sys_open("/bin",O_RDONLY|O_DIRECTORY);
    if(fd>=0){
        char name[256];while(sys_getdents_full(fd,name,sizeof name)>0)
            for(unsigned i=0;i<APP_N;i++)if(apps[i].name&&str_eq(name,apps[i].name))apps[i].available=1;
        sys_close(fd);
    }
    app_count=visible_count=0;
    for(unsigned i=0;i<APP_N;i++)if(apps[i].available)
        add_app(apps[i].name?apps[i].name:"",apps[i].label,apps[i].color,apps[i].icon);
    custom_apps();
    if(!visible_count&&home_offset){home_offset=0;scan_apps();return;}
    if((unsigned)focus>=visible_count)focus=0;
}
static void battery_icon(void) {
    if(battery>=0){
        char pct[6]="";unsigned n=0;
        append_uint(pct,&n,sizeof pct,(unsigned)battery);
        pct[n++]='%';pct[n]=0;
        label(127-6*(int)n,2,pct,ink,4);
    }
    roundbox(131,4,18,9,muted);rect(132,5,16,7,base);rect(149,7,2,3,muted);
    if(charging||battery>=0){
        unsigned bars=charging?battery_frame:(unsigned)(battery+24)/25;
        uint16_t color=!charging&&battery<15?0xf38c:accent;
        for(unsigned i=0;i<bars;i++)rect(133+4*(int)i,6,3,5,color);
    }else{
        /* 3x5 question mark fits entirely inside the 16x7 cavity. */
        rect(139,6,3,1,muted);rect(141,7,1,1,muted);
        rect(140,8,1,1,muted);rect(140,10,1,1,muted);
    }
}
static void bar(void) {
    rect(0,0,W,16,base);label(6,2,clock_text,ink,5);
    if(pan_state>=0){label(45,2,"BT",pan_state?accent:muted,2);rect(59,7,3,3,pan_state?accent:border);}
    battery_icon();rect(5,15,W-10,1,border);
}
static void wallpaper(void) {
    rect(0,0,W,H,base);
}
/* Every launcher item has a compact card; focus changes only its outline,
 * fill and text accent. This is visible even without colour perception. */
static void tile(int x,int y,const struct launcher_entry *a,int focused) {
    roundbox(x,y,48,43,focused?accent:border);
    roundbox(x+1,y+1,46,41,focused?highlight:panel);
    icon(a->icon,x+12,y+3,a->color);
    int len=(int)text_len(a->label);if(len>8)len=8;
    label(x+(48-6*len)/2,y+28,a->label,ink,8);
    if(focused)rect(x+18,y+40,12,1,accent);
}
static void grid(void) {
    for(unsigned i=0;i<visible_count;i++){
        int row=i>=3?1:0,col=(int)i-row*3;
        unsigned count=visible_count-(unsigned)row*3;
        if(count>3)count=3;
        int x=(count==3?5:(W-((int)count*52-4))/2)+col*52,y=(visible_count>3?20:50)+row*47;
        tile(x,y,&visible_apps[i],(int)i==focus);
    }
    if(app_count>GRID_N){
        char counter[24];counter[0]=0;unsigned n=0;
        append_uint(counter,&n,sizeof counter,home_offset/GRID_N+1);
        counter[n++]='/';counter[n]=0;
        append_uint(counter,&n,sizeof counter,(app_count+GRID_N-1)/GRID_N);
        rect(5,120,45,1,border);rect(110,120,45,1,border);
        label(80-(int)n*3,115,counter,muted,23);
    }
    if(status_error){
        char err[16]="Error ";unsigned used=6;
        append_uint(err,&used,sizeof err,(unsigned)(status_error<0?-status_error:status_error));
        roundbox(58,94,96,25,border);roundbox(59,95,94,23,panel);
        label(63,101,status_error==-ENOENT_?"Not installed":err,0xf38c,15);
    }
}
static void settings_view(void) {
    label(6,18,"Settings",ink,20);
    const char *names[]={"Appearance","Brightness","Key bindings"};
    for(int i=0;i<3;i++){
        int y=33+i*24;
        roundbox(5,y,150,22,focus==i?accent:border);
        roundbox(6,y+1,148,20,focus==i?highlight:panel);
        const uint16_t gc=focus==i?accent:muted;
        if(i==0){
            roundbox(12,y+6,10,10,gc);rect(17,y+7,4,8,panel);
        }else if(i==1){
            rect(15,y+4,4,1,gc);rect(15,y+17,4,1,gc);
            rect(10,y+10,2,2,gc);rect(22,y+10,2,2,gc);
            roundbox(13,y+7,8,8,gc);
        }else{
            roundbox(10,y+5,14,12,gc);rect(11,y+6,12,10,panel);
            rect(13,y+8,3,2,gc);rect(18,y+8,3,2,gc);rect(13,y+12,8,2,gc);
        }
        label(29,y+5,names[i],ink,15);
        if(i==0)label(150-(theme?5:4)*6,y+5,theme?"Light":"Dark",accent,5);
        if(i==1){
            if(brightness<0)label(138,y+5,"--",muted,2);
            else{
                char pct[6]="";unsigned n=0;
                append_uint(pct,&n,sizeof pct,(unsigned)brightness);
                pct[n++]='%';pct[n]=0;
                label(151-6*(int)n,y+5,pct,accent,4);
            }
        }
        if(i==2)label(143,y+5,">",accent,1);
    }
    if(status_error){
        char err[24]="Error ";unsigned n=6;
        append_uint(err,&n,sizeof err,(unsigned)-status_error);
        label(6,109,err,0xf38c,24);
    }else if(theme_saved<0)label(6,109,"Theme: session only",muted,24);
    else if(theme_saved>0){
        rect(7,115,2,2,accent);rect(9,117,2,2,accent);rect(11,113,2,4,accent);
        label(17,109,"Theme saved",accent,23);
    }
}
static void keys_view(void) {
    label(6,18,"Key bindings",ink,20);
    roundbox(5,33,150,72,border);roundbox(6,34,148,70,panel);
    label(10,38,"Edit configuration:",accent,23);
    label(10,52,"/etc/pios/wm.conf",ink,23);
    label(10,64,"or per-user:",muted,23);
    label(10,76,"~/.config/pios/",ink,23);
    label(10,88,"wm.conf",ink,23);
}
static int window_next(uint32_t after,struct wm_client *c) {
    c->after=after;
    return sys_ioctl(wm,WMIO_NEXT,c);
}
static int window_lookup(uint32_t pid,struct wm_client *c) {
    return pid&&window_next(pid-1,c)>0&&c->pid==pid;
}
static int select_window(uint32_t pid) {
    int rc=svc3(SYS_IOCTL,wm,WMIO_FOCUS,pid);
    if(rc<0)return rc;
    active_pid=pid;
    active_revision=0;
    active_valid=0;
    for(unsigned i=0;i<sizeof routed_keys;i++)routed_keys[i]=0;
    redraw=1;
    return 0;
}
static void show_windows(void) {
    struct wm_client c;
    if(active_pid)selected_pid=active_pid;
    if(!window_lookup(selected_pid,&c))
        selected_pid=window_next(0,&c)>0?c.pid:0;
    if(select_window(0)<0)return;
    page=WINDOWS;
}
static void home(void);
static void return_home(void) {
    if(select_window(0)<0)return;
    pending_pid=selected_pid=0;
    home();
}
static void window_step(int next) {
    struct wm_client c;
    if(next){
        if(window_next(selected_pid,&c)>0||window_next(0,&c)>0)selected_pid=c.pid;
    }else{
        uint32_t prev=0,last=0;
        while(window_next(last,&c)>0){
            if(c.pid==selected_pid)prev=last;
            last=c.pid;
        }
        selected_pid=prev?prev:last;
    }
}
static void window_view(void) {
    struct wm_client c;
    uint32_t cursor=0;
    unsigned index=0,selected_index=0,total=0,offset=0,row_start=0;
    label(6,17,"Running apps",ink,20);
    while(window_next(cursor,&c)>0){
        if(total==row_start+5)row_start=total;
        if(c.pid==selected_pid){selected_index=total;offset=row_start;}
        cursor=c.pid;total++;
    }
    cursor=0;
    int rows=0;
    while(rows<5&&window_next(cursor,&c)>0){
        cursor=c.pid;
        if(index++<offset)continue;
        int y=32+rows++*16;
        roundbox(5,y,148,15,c.pid==selected_pid?accent:border);
        roundbox(6,y+1,146,13,c.pid==selected_pid?highlight:panel);
        uint16_t mark=0x8dbe;
        for(unsigned j=0;j<APP_N;j++)if(apps[j].name&&str_eq(c.name,apps[j].name))mark=apps[j].color;
        roundbox(9,y+3,9,9,mark);
        char initial[2]={c.name[0],0};
        label(11,y+1,initial,0x18c4,1);
        label(23,y+1,c.name,ink,14);
        char pid[12]="";unsigned n=0;
        append_uint(pid,&n,sizeof pid,c.pid);
        label(149-(int)n*6,y+1,pid,muted,10);
    }
    if(!total){roundbox(5,38,150,28,border);roundbox(6,39,148,26,panel);label(13,46,"No running apps",muted,24);}
    if(total>5){rect(156,32,2,80,border);rect(156,32+(int)((selected_index*66u)/total),2,14,accent);}
}
static int submit(void) {
    int rc=svc3(SYS_IOCTL,fb,FBIO_WAIT_WRITABLE,100);
    if(rc==-ETIMEDOUT_||rc==-EAGAIN_)return 0;
    if(rc<0)return rc;
    rc=sys_write(fb,pixels,sizeof pixels);
    if(rc==sizeof pixels){redraw=0;return 0;}
    return rc<0?rc:-EIO_;
}
static int draw(void) {
    if(active_pid){
        struct wm_client c;
        if(!window_lookup(active_pid,&c)){return_home();return 0;}
        if(!active_valid||c.revision!=active_revision||c.dw||c.dh){
            struct wm_copy copy={.pid=active_pid,.x=0,.y=0,.w=W,.h=H,.stride=W,.pixels=&pixels[0][0]};
            if(active_valid&&c.dw&&c.dh&&c.dx+c.dw<=W&&c.dy+c.dh<=H){
                copy.x=c.dx;copy.y=c.dy;copy.w=c.dw;copy.h=c.dh;copy.pixels=&pixels[c.dy][c.dx];
            }
            int rc=sys_ioctl(wm,WMIO_COPY,&copy);
            if(rc<0){return_home();status_error=rc;return 0;}
            /* Keep a complete logical surface in the compositor. COPY of a
             * dirty rectangle leaves the other pixels untouched. Changes
             * newer than this NEXT either fit inside that rectangle and are
             * already copied, or remain pending for the next iteration. */
            active_revision=c.revision;
            active_valid=1;
        }
        return submit();
    }
    palette();wallpaper();bar();
    if(page==SETTINGS)settings_view();else if(page==KEYS)keys_view();
    else if(page==WINDOWS)window_view();else grid();
    return submit();
}
static void defaults(void){
    keybind[VITA_LEFT]=LEFT+1;keybind['4']=LEFT+1;
    keybind[VITA_RIGHT]=RIGHT+1;keybind['6']=RIGHT+1;
    keybind[VITA_UP]=UP+1;keybind['2']=UP+1;
    keybind[VITA_DOWN]=DOWN+1;keybind['8']=DOWN+1;
    keybind[VITA_OK]=OPEN+1;keybind['5']=OPEN+1;
    keybind[VITA_SOFT_RIGHT]=BACK+1;keybind[VITA_SOFT_LEFT]=MENU+1;
    keybind[VITA_DIAL]=NEXT+1;
    keybind[INPUT_FN|'6']=SWITCH+1;
}
static int key_number(const char *name,unsigned *k) {
    unsigned modifier=0;
    if(name[0]=='s'&&name[1]=='o'&&name[2]=='s'&&name[3]=='+'){modifier=INPUT_FN;name+=4;}
    const char *names[]={"up","down","left","right","ok","softleft","softright","green"};
    const unsigned codes[]={VITA_UP,VITA_DOWN,VITA_LEFT,VITA_RIGHT,VITA_OK,VITA_SOFT_LEFT,VITA_SOFT_RIGHT,VITA_DIAL};
    for(unsigned i=0;i<sizeof codes/sizeof codes[0];i++)if(str_eq(name,names[i])){*k=codes[i]|modifier;return 1;}
    if(name[0]>='0'&&name[0]<='9'&&!name[1]){*k=(unsigned)name[0]|modifier;return 1;}
    if(!parse_u32(name,k)||*k>=INPUT_FN)return 0;
    *k|=modifier;return 1;
}
static void conf(const char *file) {
    char buf[768];if(read_text(file,buf,sizeof buf)<=0)return;
    char *p=buf;
    const char *acts[]={"left","right","up","down","open","back","menu","next","windows"};
    while(*p){
        char *line=p;while(*p&&*p!='\n')p++;if(*p)*p++=0;
        while(*line==' '||*line=='\t')line++;
        if(str_eq(line,"theme=light"))theme=1;
        else if(str_eq(line,"theme=dark"))theme=0;
        else if(line[0]=='b'&&line[1]=='i'&&line[2]=='n'&&line[3]=='d'&&line[4]==' '){
            line+=5;char *v=line;while(*v&&*v!=' ')v++;if(!*v)continue;*v++=0;
            unsigned k=0;
            if(!key_number(line,&k)||k>=sizeof keybind)continue;
            for(unsigned i=0;i<ACTIONS;i++)if(str_eq(v,acts[i]))keybind[k]=i+1;
        }
    }
}
/* Keep UI preferences separate from hand-edited key bindings. No user
 * configuration is truncated or generated from a partial parse. */
static void appearance_read(const char *home_dir) {
    if(!home_dir||home_dir[0]!='/'||text_len(home_dir)+25>=sizeof appearance_path)return;
    copy_str(appearance_path,home_dir);
    copy_str(appearance_path+text_len(appearance_path),"/.config/pios/appearance");
    char value[4];
    if(read_text(appearance_path,value,sizeof value)==1&&(value[0]=='0'||value[0]=='1'))
        theme=value[0]-'0';
}
static void appearance_save(void) {
    theme_saved=-1;
    if(!appearance_path[0])return;
    char path[PROC_PATH];
    copy_str(path,appearance_path);
    unsigned n=text_len(path);
    while(n&&path[n-1]!='/')n--;
    path[n-1]=0; /* HOME/.config/pios */
    unsigned parent=n-1;
    while(parent&&path[parent-1]!='/')parent--;
    path[parent-1]=0; /* HOME/.config */
    int rc=sys_mkdir(path);
    if(rc<0&&rc!=-EEXIST_)return;
    path[parent-1]='/';
    rc=sys_mkdir(path);
    if(rc<0&&rc!=-EEXIST_)return;
    int fd=sys_open(appearance_path,O_WRONLY|O_CREAT|O_TRUNC);
    if(fd<0)return;
    char value=(char)('0'+theme);
    int wrote=sys_write(fd,&value,1);
    rc=sys_close(fd);
    if(wrote==1&&rc==0)theme_saved=1;
}
static int take_display(void) {
    fb=display_open("desktop");if(fb<0)return fb;
    input=sys_open("/dev/input0",O_RDONLY);
    if(input<0){sys_close(fb);fb=-1;return input;}
    wm=sys_open("/dev/wm0",O_RDWR);
    if(wm<0){int rc=wm;sys_close(input);sys_close(fb);input=fb=-1;return rc;}
    int rc=svc3(SYS_IOCTL,input,INPUTIO_ROUTING,INPUT_ROUTE_INTERRUPT|INPUT_ROUTE_FN);
    if(rc<0){sys_close(wm);sys_close(input);sys_close(fb);wm=input=fb=-1;return rc;}
    return 0;
}
static void release_display(void){if(wm>=0)sys_close(wm);if(input>=0)sys_close(input);if(fb>=0)sys_close(fb);wm=input=fb=-1;}
static void home(void){page=HOME;focus=0;home_offset=0;status_error=0;scan_apps();}
static void launch(void) {
    if((unsigned)focus>=visible_count||pending_pid)return;
    const struct launcher_entry *a=&visible_apps[focus];
    if(!a->name[0]){page=SETTINGS;focus=0;theme_saved=0;return;}
    char exe[6+BIN_NAME];copy_str(exe,"/bin/");copy_str(exe+5,a->name);
    char *args[]={exe,0,0};
    unsigned argc=1;
    if(a->icon==TERMINAL||a->icon==FOLDER||a->icon==SYSTEM||a->icon==MONITOR){args[1]=theme?"--light":"--dark";argc=2;}
    int pid=spawnve_flags(exe,argc,args,environ,SPAWN_NEW_PGROUP);
    if(pid>0)pending_pid=(uint32_t)pid;
    else status_error=pid;
}
static void handle(unsigned a) {
    status_error=0;
    if(page==WINDOWS){
        if(a==BACK||a==MENU){home();return;}
        if(a==DOWN||a==NEXT||a==RIGHT){window_step(1);return;}
        if(a==UP||a==LEFT){window_step(0);return;}
        if(a==OPEN&&selected_pid)select_window(selected_pid);
        return;
    }
    if(page==KEYS){if(a==MENU)home();else if(a==BACK||a==OPEN){page=SETTINGS;focus=2;}return;}
    if(page==SETTINGS){
        if(a==BACK||a==MENU){home();return;}
        if(a==DOWN||a==NEXT)focus=focus==2?0:focus+1;
        if(a==UP)focus=focus==0?2:focus-1;
        if(focus==0&&(a==LEFT||a==RIGHT||a==OPEN)){theme=!theme;appearance_save();}
        if(focus==1&&(a==LEFT||a==RIGHT||a==OPEN)){
            int n=brightness<0?50:brightness+(a==LEFT?-10:10);
            if(n<10)n=10;if(n>100)n=100;
            int rc=sys_light(n);
            if(rc==0)brightness=n;else status_error=rc;
        }
        if(focus==2&&a==OPEN)page=KEYS;
        return;
    }
    if(a==BACK){if(transient)running=0;return;}
    if(a==MENU){home();return;}
    if(a==OPEN){launch();return;}
    unsigned index=home_offset+(unsigned)focus;
    if(a==LEFT)index=index?index-1:app_count-1;
    if(a==RIGHT||a==NEXT)index=index+1>=app_count?0:index+1;
    if(a==UP&&index>=3)index-=3;
    if(a==DOWN&&index+3<app_count)index+=3;
    else if(a==DOWN&&index+3>=app_count&&((unsigned)focus<3)&&visible_count>3)index=app_count-1;
    /* The freestanding ARM user runtime exports quotient-only division. */
    extern unsigned __aeabi_uidiv(unsigned, unsigned);
    unsigned offset=__aeabi_uidiv(index,GRID_N)*GRID_N;
    if(offset!=home_offset){home_offset=offset;scan_apps();}
    focus=index>=home_offset&&index-home_offset<visible_count?(int)(index-home_offset):0;
}
static void close_window(uint32_t pid) {
    struct wm_signal request={.pid=pid,.signal=SIGTERM};
    int rc=sys_ioctl(wm,WMIO_SIGNAL,&request);
    if(rc<0){status_error=rc;redraw=1;return;}
    return_home();
}
static void dispatch_key(const struct input_event *e) {
    unsigned key=e->key;
    if(e->type==INPUT_TICK)return;
    if(key<sizeof keybind&&keybind[key]==SWITCH+1){
        if(e->type==INPUT_PRESS){
            if(!active_pid&&page==WINDOWS){home();redraw=1;}
            else{pending_pid=0;show_windows();}
        }
        return;
    }
    if(e->type==INPUT_PRESS&&key==WM_RED){
        if(active_pid)close_window(active_pid);
        else if(page==WINDOWS&&selected_pid)close_window(selected_pid);
        else if(page!=HOME){pending_pid=0;home();redraw=1;}
        else if(transient)running=0;
        return;
    }
    if(active_pid){
        if(e->type==INPUT_DROPPED)
            for(unsigned i=0;i<sizeof routed_keys;i++)routed_keys[i]=0;
        else if(e->type==INPUT_PRESS||e->type==INPUT_RELEASE){
            if(key==WM_RED||key>=sizeof routed_keys*8)return;
            uint8_t mask=(uint8_t)(1u<<(key&7)),*slot=&routed_keys[key>>3];
            if(e->type==INPUT_PRESS)*slot|=mask;
            else{
                if(!(*slot&mask))return;
                *slot&=(uint8_t)~mask;
            }
        }
        sys_ioctl(wm,WMIO_KEY,(void *)e);
    }else if(!pending_pid&&e->type==INPUT_PRESS&&key<sizeof keybind&&keybind[key]){
        handle(keybind[key]-1);
        redraw=1;
    }
}
static void window_refresh(unsigned flags) {
    struct wm_client c;
    if(pending_pid){
        uint32_t after=0;
        while(window_next(after,&c)>0){
            if(c.pgid==pending_pid){
                pending_pid=0;
                select_window(c.pid);
                break;
            }
            after=c.pid;
        }
    }
    if(active_pid){
        if(!window_lookup(active_pid,&c))return_home();
        else if(c.revision!=active_revision||c.dw||c.dh)redraw=1;
    }else if(page==WINDOWS&&(flags&WM_CHANGE)){
        if(!window_lookup(selected_pid,&c))
            selected_pid=window_next(0,&c)>0?c.pid:0;
        redraw=1;
    }
}
static void reap_children(void) {
    int child,status_code;
    while((child=sys_waitpid(-1,&status_code,WAIT_NOHANG))>0){
        if((uint32_t)child==pending_pid){
            pending_pid=0;
            status_error=status_code?-EIO_:0;
            redraw=1;
        }
    }
}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp) {
    env_init(envp);
    if(argc==2&&cli_info("desktop",argv[1],"desktop [--session|--transient]\nLaunch the PiOS graphical desktop.",1))sys_exit(0);
    if(argc==2&&str_eq(argv[1],"--transient"))transient=1;
    else if(argc!=1&&!(argc==2&&str_eq(argv[1],"--session"))){err_text("usage: desktop [--session|--transient]");sys_exit(2);}
    defaults();conf("/etc/pios/wm.conf");
    char cfg[PROC_PATH];const char *h=getenv("HOME");
    if(h&&text_len(h)+24<sizeof cfg){copy_str(cfg,h);copy_str(cfg+text_len(cfg),"/.config/pios/wm.conf");conf(cfg);}
    appearance_read(h);
    int rc=take_display();
    if(rc<0){err_text("desktop: graphical server unavailable ");put_err(rc);err_text("\n");sys_exit(1);}
    scan_apps();status();
    unsigned flags=WM_CHANGE;
    while(running){
        struct input_poll poll;
        for(unsigned i=0;i<64;i++){
            rc=sys_ioctl(input,INPUTIO_POLL,&poll);
            if(rc<=0)break;
            dispatch_key(&poll.event);
            if(!running)break;
        }
        if(rc<0||!running)break;
        reap_children();
        if((flags&(WM_CHANGE|WM_DAMAGE))||pending_pid)window_refresh(flags);
        if((int32_t)(poll.now_ms-next_status)>=0){
            next_status=poll.now_ms+10000;
            status();
            if(!active_pid)redraw=1;
        }
        if(charging&&!active_pid&&(int32_t)(poll.now_ms-next_battery_frame)>=0){
            next_battery_frame=poll.now_ms+500;
            if(++battery_frame==5)battery_frame=0;
            redraw=1;
        }
        if(redraw&&draw()<0)break;
        /* Animate only while the desktop bar is visible. No extra polling
         * or frames while a fullscreen client owns the visible surface. */
        rc=svc3(SYS_IOCTL,wm,WMIO_WAIT,pending_pid||redraw?100:
                charging&&!active_pid?500:1000);
        if(rc<0&&rc!=-EINTR_)break;
        flags=rc<0?0:(unsigned)rc;
    }
    release_display();sys_exit(0);
}
