#define CLI_VERSION "1.0.0"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/keys.h"
#include "pios/input.h"
#include "../../drivers/video/font.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { W=160, H=128, ROWS=6 };
static uint16_t pixels[H][W];
static uint16_t base,panel,border,ink,muted,accent;
static int theme,fb=-1,input=-1,page,running=1;
static unsigned first,total,count,ram[3],swap[5],cpu,ram_ok,swap_ok,cpu_ok;
static char disk[512],buf[512];
static void *sample_allocate_page(void){int p=svc3(SYS_ALLOC_PAGE,0,0,0);return p<0?0:(void *)(uintptr_t)p;}
#include "rows.h"
static void rect(int x,int y,int w,int h,uint16_t c) {
    for(int j=y;j<y+h;j++)if(j>=0&&j<H)
        for(int i=x;i<x+w;i++)if(i>=0&&i<W)pixels[j][i]=c;
}
static void rounded(int x,int y,int w,int h,uint16_t c) {
    rect(x+2,y,w-4,h,c);rect(x,y+2,w,h-4,c);
    rect(x+1,y+1,1,1,c);rect(x+w-2,y+1,1,1,c);
    rect(x+1,y+h-2,1,1,c);rect(x+w-2,y+h-2,1,1,c);
}
static uint16_t blend(uint16_t a,uint16_t b,unsigned alpha) {
    unsigned r=((a>>11)*alpha+(b>>11)*(15-alpha)+7)/15;
    unsigned g=(((a>>5)&63)*alpha+((b>>5)&63)*(15-alpha)+7)/15;
    unsigned bl=((a&31)*alpha+(b&31)*(15-alpha)+7)/15;
    return (uint16_t)((r<<11)|(g<<5)|bl);
}
static void label(int x,int y,const char *s,uint16_t color,unsigned limit) {
    unsigned len=text_len(s);
    for(unsigned n=0;*s&&n<limit;n++,s++,x+=6){
        unsigned ch=(unsigned char)*s;
        if(len>limit&&n+1==limit)ch='~';
        else if(ch<32||ch>126)ch='?';
        const uint8_t *g=glyphs[ch-32];
        for(int j=0;j<12;j++)if(y+j>=0&&y+j<H)
            for(int i=0;i<6;i++)if(x+i>=0&&x+i<W){
                unsigned a=g[j*3+i/2];a=i&1?a&15:a>>4;
                if(a)pixels[y+j][x+i]=blend(color,pixels[y+j][x+i],a);
            }
    }
}
static void palette(void) {
    if(theme){base=0xe75d;panel=0xffff;border=0xc638;ink=0x18c4;muted=0x5aeb;accent=0x046e;}
    else {base=0x0844;panel=0x1929;border=0x32ac;ink=0xef7e;muted=0x9db6;accent=0x5e9c;}
}
static const char *number(const char *p,unsigned *out){
    while(*p==' ')p++;
    if(*p<'0'||*p>'9')return 0;
    unsigned n=0;
    while(*p>='0'&&*p<='9') { unsigned d=(unsigned)(*p++-'0');if(n>(0xffffffffu-d)/10u)return 0;n=n*10+d; }
    *out=n;return p;
}
static int prefix(const char *p,const char *q){while(*q)if(*p++!=*q++)return 0;return 1;}
static int fields(const char *s,const char *key,unsigned *v,unsigned n){
    if(!prefix(s,key))return 0;s+=text_len(key);
    for(unsigned i=0;i<n;i++){s=number(s,v+i);if(!s)return 0;}
    return *s==0||*s=='\n'||*s==' ';
}
static void refresh(void){
    unsigned a=0,b=0;const char *p;
    cpu_ok=0;
    if(svc3(SYS_CPU,(uintptr_t)buf,sizeof buf,0)==0&&prefix(buf,"CPU proc ")){
        p=number(buf+9,&a);if(p&&*p=='.'&&(p=number(p+1,&b))&&*p=='%'&&a<=100&&b<=9&&a*10+b<=1000){cpu=a*10+b;cpu_ok=1;}
    }
    ram_ok=svc3(SYS_RAM,(uintptr_t)buf,sizeof buf,0)==0&&fields(buf,"ram ",ram,3)&&ram[1]<=ram[0];
    swap_ok=svc3(SYS_SWAP,SWAP_OP_STATUS,(uintptr_t)buf,sizeof buf)==0&&fields(buf,"swap ",swap,5);
    total=0;unsigned cursor=0;sample_begin();
    for(;;){
        struct procstat pstat;int rc=svc3(SYS_PROCSTAT,cursor,(uintptr_t)&pstat,0);
        if(rc<=0||pstat.pid<=cursor)break;cursor=pstat.pid;total++;
        if(!allocation_failed)sample_add(&pstat);
    }
    count=total;
    if(first>=count)first=count?count-1:0;
    if(page==2){if(svc3(SYS_DISKS,(uintptr_t)disk,sizeof disk,1)<0)copy_str(disk,"Storage unavailable");}
}
static void value_label(int x,int y,const char *prefix_text,unsigned n,const char *suffix,uint16_t color){char s[28]="";unsigned len=0;append_text(s,&len,sizeof s,prefix_text);append_uint(s,&len,sizeof s,n);append_text(s,&len,sizeof s,suffix);label(x,y,s,color,25);}
static void percent(char *s,unsigned len,int v){unsigned n=0;s[0]=0;if(v<0){append_text(s,&n,len,"--");return;}append_uint(s,&n,len,(unsigned)v/10);append_char(s,&n,len,'.');append_uint(s,&n,len,(unsigned)v-(unsigned)v/10*10);append_char(s,&n,len,'%');}
static void bar(int y,unsigned used,unsigned cap){rounded(8,y,144,7,border);if(cap){unsigned fill=(used<=cap?used:cap)*140u/cap;if(fill)rect(10,y+2,(int)fill,3,accent);}}
static void tabs(void){rect(0,0,W,H,base);const char *names[]={"Overview","Tasks","Storage"};int xs[]={3,60,105};for(int i=0;i<3;i++){if(i==page)rect(xs[i]-1,15,i==0?50:39,2,accent);label(xs[i],2,names[i],i==page?ink:muted,9);}rect(0,17,W,1,border);}
static void overview(void){
    char s[29];unsigned n=0;label(8,22,"CPU processes",ink,16);percent(s,sizeof s,cpu_ok?(int)cpu:-1);label(110,22,s,accent,8);bar(36,cpu_ok?cpu:0,cpu_ok?1000:0);
    label(8,48,"RAM",ink,8);
    if(ram_ok){s[0]=0;n=0;append_uint(s,&n,sizeof s,ram[1]);append_char(s,&n,sizeof s,'/');append_uint(s,&n,sizeof s,ram[0]);append_text(s,&n,sizeof s," KiB");label(51,48,s,accent,18);bar(62,ram[1],ram[0]);value_label(8,72,"Free ",ram[2]," KiB",muted);}else label(53,48,"Unavailable",muted,15);
    if(swap_ok){int y=88;if(swap[2]){s[0]=0;n=0;append_text(s,&n,sizeof s,"Swap RAM ");append_uint(s,&n,sizeof s,swap[1]);append_char(s,&n,sizeof s,'/');append_uint(s,&n,sizeof s,swap[2]);append_text(s,&n,sizeof s," K");label(8,y,s,ink,25);y+=14;}if(swap[4]){s[0]=0;n=0;append_text(s,&n,sizeof s,"Swap SD  ");append_uint(s,&n,sizeof s,swap[3]);append_char(s,&n,sizeof s,'/');append_uint(s,&n,sizeof s,swap[4]);append_text(s,&n,sizeof s," K");label(8,y,s,ink,25);}}
    value_label(8,116,"Processes ",total,"",muted);
}
static void tasks(void){
    label(5,20,"PID",muted,4);label(34,20,"Name",muted,4);label(95,20,"CPU",muted,4);label(130,20,"KiB",muted,4);
    struct row *r=sorted;
    unsigned cursor=0, skipped=0;
    if(!allocation_failed){while(r&&skipped++<first)r=r->next;}
    else {while(skipped++<first){struct procstat pstat;if(svc3(SYS_PROCSTAT,cursor,(uintptr_t)&pstat,0)<=0)break;cursor=pstat.pid;}}
    for(unsigned i=0;i<ROWS&&i+first<count;i++){
        struct row streamed;
        if(allocation_failed){if(svc3(SYS_PROCSTAT,cursor,(uintptr_t)&streamed.p,0)<=0)break;cursor=streamed.p.pid;streamed.cpu=-1;struct row *known=find_row(cursor);if(known&&known->generation==generation)streamed.cpu=known->cpu;r=&streamed;}
        if(!r)break;
        int y=34+(int)i*13;rounded(3,y,154,12,panel);
        value_label(5,y,"",r->p.pid,"",muted);label(34,y,r->p.name,ink,10);
        char s[12];percent(s,sizeof s,r->cpu);label(95,y,s,accent,6);value_label(130,y,"",r->p.kib,"",ink);
        if(!allocation_failed)r=r->next;
    }
    char s[25]="";unsigned n=0;append_uint(s,&n,sizeof s,count?first+1:0);append_char(s,&n,sizeof s,'-');append_uint(s,&n,sizeof s,first+ROWS<count?first+ROWS:count);append_char(s,&n,sizeof s,'/');append_uint(s,&n,sizeof s,total);if(allocation_failed)append_text(s,&n,sizeof s," PID order");label(6,116,s,muted,25);
}
static void storage(void){
    const char *p=disk;unsigned row=0;while(*p&&row<7){char s[27];unsigned n=0;while(*p&&*p!='\n'){if(n<26)s[n++]=*p;p++;}s[n]=0;if(*p)p++;label(4,21+(int)row*14,s,row?ink:muted,25);row++;}
}
static int present(void){tabs();if(page==0)overview();else if(page==1)tasks();else storage();int rc;do{rc=svc3(SYS_IOCTL,fb,FBIO_WAIT_WRITABLE,100);}while(rc==-ETIMEDOUT_||rc==-EAGAIN_);if(rc<0)return rc;rc=sys_write(fb,pixels,sizeof pixels);return rc==(int)sizeof pixels?0:rc<0?rc:-EIO_;}
static void appearance(void){const char *home=getenv("HOME");if(!home||home[0]!='/')return;char path[PROC_PATH];unsigned n=0;path[0]=0;append_text(path,&n,sizeof path,home);append_text(path,&n,sizeof path,"/.config/pios/appearance");int fd=sys_open(path,O_RDONLY);if(fd>=0){char c;if(sys_read(fd,&c,1)==1&&c=='1')theme=1;sys_close(fd);}}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp){
    env_init(envp);appearance();if(argc==2&&cli_info("monitor",argv[1],"monitor [--light|--dark]\nGraphical system monitor.",1))sys_exit(0);
    for(int i=1;i<argc;i++){if(str_eq(argv[i],"--light"))theme=1;else if(str_eq(argv[i],"--dark"))theme=0;else sys_exit(2);}
    fb=display_open("monitor");if(fb<0)sys_exit(1);input=sys_open("/dev/input0",O_RDONLY);if(input<0){sys_close(fb);sys_exit(1);}palette();refresh();int rc=present();unsigned last=0;int started=0;
    while(!rc&&running){struct input_event e;int n=sys_read(input,&e,sizeof e);if(n!=(int)sizeof e){rc=n<0?n:-EIO_;break;}int paint=0;if(!started){last=e.ms;started=1;}
        if(e.type==INPUT_PRESS){switch(e.key){case VITA_SOFT_RIGHT:running=0;break;case VITA_SOFT_LEFT:case VITA_RIGHT:case '6':page=page==2?0:page+1;refresh();paint=1;break;case VITA_LEFT:case '4':page=page==0?2:page-1;refresh();paint=1;break;case VITA_UP:case '2':if(page==1&&first){first--;paint=1;}break;case VITA_DOWN:case '8':if(page==1&&first+ROWS<count){first++;paint=1;}break;case VITA_DIAL:refresh();paint=1;break;default:break;}}
        if(e.ms-last>=1000){last=e.ms;refresh();paint=1;}if(paint&&running)rc=present();}
    sys_close(input);sys_close(fb);sys_exit(rc<0?1:0);
}
