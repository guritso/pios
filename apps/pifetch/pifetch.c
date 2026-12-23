/* Standalone PiOS system summary. No register access, network requests or
 * fabricated defaults. A missing source removes just that field. */
#include "env.h"
#include "pios/bin.h"
#include "pios/tty.h"
#define VERSION "1.0.0"
PIOS_PACKAGE_VERSION(VERSION);

enum { FACT_SIZE=100, MAX_FACTS=15 };
struct fact { const char *label; char value[FACT_SIZE]; };
static struct fact facts[MAX_FACTS];
static unsigned nfacts, cols=26;
static char raw[1024], reply[OUT_CAP];
static int ansi, graphics, wide;
static const char *const art[]={
    "    .============.",
    "  .'___  __  ___.'",
    "      / /  | |",
    "     / /   | |",
    "    /_/    | |__",
    "           \\___/"
};

static int digit(char c) { return c>='0' && c<='9'; }
static int prefix(const char *s,const char *p) {
    while(*p && *s==*p) { ++s; ++p; }
    return !*p;
}
static int decimal(const char **src,unsigned *result) {
    const char *s=*src; unsigned value=0;
    if(!digit(*s)) return 0;
    while(digit(*s)) {
        unsigned d=(unsigned)(*s++-'0');
        if(value>429496729u || (value==429496729u && d>5)) return 0;
        value=value*10+d;
    }
    *src=s; *result=value; return 1;
}
static int tuple(const char *s,const char *head,unsigned *v,unsigned count) {
    if(!prefix(s,head)) return 0;
    s+=text_len(head);
    for(unsigned i=0;i<count;i++) {
        if(*s!=' ') return 0;
        while(*s==' ') s++;
        if(!decimal(&s,&v[i])) return 0;
    }
    return !*s || *s=='\n';
}
static char *next_word(char **p) {
    char *s=*p;
    while(*s==' ') ++s;
    char *start=s;
    while(*s && *s!=' ') ++s;
    if(*s) *s++=0;
    *p=s; return start;
}
static char *line(char **p) {
    char *s=*p;
    if(!*s) return 0;
    while(**p && **p!='\n') ++*p;
    if(**p) *(*p)++=0;
    return s;
}
static int proc_read(const char *path) {
    int fd=sys_open(path,O_RDONLY);
    if(fd<0) return 0;
    int n=sys_read(fd,raw,sizeof raw-1);
    sys_close(fd);
    if(n<=0) return 0;
    raw[n]=0; return 1;
}
static void add(const char *label,const char *s) {
    if(nfacts>=MAX_FACTS || !s || !*s) return;
    struct fact *f=&facts[nfacts]; unsigned n=0;
    while(*s && *s!='\n' && *s!='\r' && n+1<sizeof f->value) {
        unsigned char c=(unsigned char)*s++;
        f->value[n++]=(c>=32 && c<127)?(char)c:'?';
    }
    if(!n) return;
    f->label=label; f->value[n]=0; ++nfacts;
}
static void joined(const char *label,const char *a,const char *sep,const char *b) {
    char s[FACT_SIZE]; unsigned n=0;
    append_text(s,&n,sizeof s,a); append_text(s,&n,sizeof s,sep);
    append_text(s,&n,sizeof s,b); add(label,s);
}
static void version_fields(void) {
    if(!proc_read("/proc/version")) return;
    char *p=raw; (void)line(&p); p=raw;
    char *os=next_word(&p), *release=next_word(&p);
    if(!*os) return;
    joined("Kernel",os,*release?" ":"",release);
    if(str_eq(p,"ARM926 Unicorn")) {
        char *cpu=next_word(&p); joined("Host",p," ","(emu)"); add("CPU",cpu);
    } else if(str_eq(p,"armv5te VITA IV SC6531E")) {
        /* Only label a target the kernel actually identified; the banner
         * supplies the SoC and instruction set, not a measured clock. */
        char *arch=next_word(&p), *model=next_word(&p), *revision=next_word(&p);
        joined("Host",model," ",revision); joined("SoC",p," / ",arch);
    } else if(*p) add("Target",p);
}
static void uptime_field(void) {
    if(!proc_read("/proc/uptime")) return;
    const char *p=raw; unsigned ms;
    if(!decimal(&p,&ms) || !prefix(p," ms")) return;
    /* The small PiOS Thumb runtime exports quotient-only division. Keep the
     * remainders from that quotient rather than requiring a second ABI. */
    extern unsigned __aeabi_uidiv(unsigned,unsigned);
    unsigned s=ms/1000, minutes=__aeabi_uidiv(s,60), hours=__aeabi_uidiv(minutes,60);
    unsigned d=__aeabi_uidiv(hours,24), h=hours-d*24, m=minutes-hours*60, n=0;
    char b[45]; b[0]=0;
    if(d) { append_uint(b,&n,sizeof b,d); append_text(b,&n,sizeof b,"d "); }
    if(h || d) { append_uint(b,&n,sizeof b,h); append_text(b,&n,sizeof b,"h "); }
    if(m || h || d) { append_uint(b,&n,sizeof b,m); append_text(b,&n,sizeof b,"m "); }
    append_uint(b,&n,sizeof b,s-minutes*60); append_text(b,&n,sizeof b,"s"); add("Uptime",b);
}
static void usage(const char *label,unsigned used,unsigned total) {
    if(!total || used>total) return;
    char b[40]; unsigned n=0;
    append_uint(b,&n,sizeof b,used); append_text(b,&n,sizeof b," / ");
    append_uint(b,&n,sizeof b,total); append_text(b,&n,sizeof b," KiB"); add(label,b);
}
static void memory_fields(void) {
    unsigned v[5];
    if(svc3(SYS_RAM,(uintptr_t)reply,sizeof reply,0)==0 && tuple(reply,"ram",v,3))
        usage("RAM",v[1],v[0]);
    if(svc3(SYS_SWAP,SWAP_OP_STATUS,(uintptr_t)reply,sizeof reply)==0 && tuple(reply,"swap",v,5)) {
        usage("RAM swap",v[1],v[2]); usage("SD swap",v[3],v[4]);
    }
}
static void storage_field(void) {
    /* Block-device capacity only: df's free-space count can trigger a scan
     * of a large FAT. A fetch should not start one for a cosmetic field. */
    if(svc3(SYS_DISKS,(uintptr_t)reply,sizeof reply,2)) return;
    char *p=reply, *l;
    while((l=line(&p))) {
        if(!prefix(l,"mmcblk0 ")) continue;
        l+=8;
        char *size=next_word(&l);
        if(!digit(*size) || !prefix(l,"/sd")) continue;
        unsigned len=text_len(size); char unit=size[len-1]; const char *suffix;
        if(unit=='B') suffix=" B";
        else if(unit=='K') suffix=" KiB";
        else if(unit=='M') suffix=" MiB";
        else if(unit=='G') suffix=" GiB";
        else if(unit=='T') suffix=" TiB";
        else continue;
        size[len-1]=0; joined("SD card",size,suffix,""); return;
    }
}
static void package_field(void) {
    unsigned count=0; char cursor[13]="", *p, *l;
    for(;;) {
        if(svc4(SYS_PKG,0,(uintptr_t)cursor,(uintptr_t)reply,sizeof reply)) return;
        p=reply; unsigned before=count; cursor[0]=0;
        while((l=line(&p))) {
            if(prefix(l,"next=+")) {
                const char *k=l+6; unsigned next;
                if(!decimal(&k,&next)||*k||*p||next!=count||count==before) return;
                unsigned n=0; append_char(cursor,&n,sizeof cursor,'+');
                append_uint(cursor,&n,sizeof cursor,next);
            } else {
                char *name=next_word(&l);
                if(!*name || !*l) return;
                ++count;
            }
        }
        if(!cursor[0]) break;
    }
    char b[16]; unsigned n=0; append_uint(b,&n,sizeof b,count); add("Packages",b);
}
static int ipv4(const char *s) {
    for(unsigned i=0;i<4;i++) {
        unsigned v; if(!decimal(&s,&v)||v>255) return 0;
        if(i<3 && *s++!='.') return 0;
    }
    return !*s;
}
static void network_fields(void) {
    if(!proc_read("/proc/net")) return;
    char *p=raw, *first=line(&p);
    if(!first) return;
    if(prefix(first,"PAN ") && ipv4(first+4)) {
        add("Link","Bluetooth PAN"); add("IPv4",first+4);
    } else if(str_eq(first,"PAN no target: bt scan")) add("Link","PAN / no target");
    else add("Link",first);
}
static void battery_field(void) {
    if(!proc_read("/proc/battery")) return;
    char *p=raw,*l; unsigned present=2, mv=0, pct=101;
    while((l=line(&p))) {
        const char *v=l;
        if(prefix(l,"present=")) { v+=8; if(!decimal(&v,&present)||*v) present=2; }
        else if(prefix(l,"mV=")) { v+=3; if(!decimal(&v,&mv)||*v) mv=0; }
        else if(prefix(l,"estimated_pct=")) { v+=14; if(!decimal(&v,&pct)||*v) pct=101; }
    }
    if(!present) { add("Battery","no pack"); return; }
    if(present!=1) return;
    char s[40]=""; unsigned n=0;
    if(pct<=100) { append_char(s,&n,sizeof s,'~'); append_uint(s,&n,sizeof s,pct); append_char(s,&n,sizeof s,'%'); }
    if(mv) {
        if(n) append_text(s,&n,sizeof s," / ");
        append_uint(s,&n,sizeof s,mv); append_text(s,&n,sizeof s," mV");
    }
    add("Battery",n?s:"present");
}

/* Visible columns and ANSI byte counts must stay independent. On small TTYs
 * wrap continuation lines by words instead of truncating a measured value. */
static struct { char bytes[256]; unsigned n, x, row; } out;
static void word(const char *s) {
    append_text(out.bytes,&out.n,sizeof out.bytes,s); out.x+=text_len(s);
}
static void color(const char *s) {
    if(ansi) append_text(out.bytes,&out.n,sizeof out.bytes,s);
}
static void spaces(unsigned target) {
    while(out.x<target){ append_char(out.bytes,&out.n,sizeof out.bytes,' '); ++out.x; }
}
static void newline(void) {
    append_char(out.bytes,&out.n,sizeof out.bytes,'\n');
    unsigned sent=0;
    while(sent<out.n) {
        int n=sys_write(1,out.bytes+sent,out.n-sent);
        if(n==-EINTR_) continue;
        if(n<=0 || (unsigned)n>out.n-sent) sys_exit(1);
        sent+=(unsigned)n;
    }
    out.x=out.n=0; out.bytes[0]=0; ++out.row;
}
static void logo_column(void) {
    if(!wide) return;
    if(out.row<sizeof art/sizeof art[0]) {
        color("\033[36m"); word(art[out.row]); color("\033[0m");
    }
    spaces(20);
}
static void fact_row(const struct fact *f) {
    logo_column();
    unsigned beginning=out.x;
    color("\033[36m"); word(f->label); color("\033[0m"); word(":");
    if(cols>=25 && graphics) spaces(beginning+9);
    if(out.x<cols-1 && (cols>=25 || !graphics)) word(" ");
    else { newline(); logo_column(); }
    const char *p=f->value;
    while(*p) {
        unsigned room=cols>out.x?cols-out.x:0, left=text_len(p), take=left;
        if(take>room) {
            take=room;
            while(take && p[take]!=' ') --take;
            if(!take) {
                if(out.x>beginning && left<=cols-beginning) { newline(); logo_column(); continue; }
                take=room;
            }
        }
        for(unsigned i=0;i<take;++i){ append_char(out.bytes,&out.n,sizeof out.bytes,p[i]); ++out.x; }
        p+=take; while(*p==' ') ++p;
        if(*p) { newline(); logo_column(); }
    }
    newline();
}
static void draw(void) {
    if(wide) {
        logo_column(); color("\033[1;36m"); word("pifetch"); color("\033[0m"); newline();
        logo_column(); word("-------"); newline();
    } else if(graphics && cols>=20) {
        color("\033[36m"); word("   ========  "); color("\033[1;36m"); word("pifetch"); color("\033[0m"); newline();
        color("\033[36m"); word("    /_/ |__)"); color("\033[0m"); newline();
    }
    for(unsigned i=0;i<nfacts;i++) fact_row(&facts[i]);
    while(wide && out.row<sizeof art/sizeof art[0]) { logo_column(); newline(); }
}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp) {
    env_init(envp);
    int tty=svc3(SYS_ISATTY,1,0,0)==1, local=tty_vt_number(sys_tty())!=0;
    graphics=tty; ansi=tty && !local && !getenv("NO_COLOR");
    const char *term=getenv("TERM"); if(term&&str_eq(term,"dumb")) ansi=0;
    struct winsize ws;
    if(tty && !sys_ioctl(1,TIOCGWINSZ,&ws) && ws.ws_col>=12) cols=ws.ws_col;
    else if(!tty) cols=100;
    for(int i=1;i<argc;i++) {
        if(str_eq(argv[i],"-V")||str_eq(argv[i],"--version")) { put("pifetch " VERSION "\n"); sys_exit(0); }
        if(str_eq(argv[i],"-h")||str_eq(argv[i],"--help")) {
            put("pifetch [--plain | --logo] [--no-color] [--width 12..160]\n"); sys_exit(0);
        }
        if(str_eq(argv[i],"--plain")) { graphics=ansi=0; }
        else if(str_eq(argv[i],"--logo")) graphics=1;
        else if(str_eq(argv[i],"--no-color")) ansi=0;
        else if(str_eq(argv[i],"--width")&&i+1<argc) {
            const char *s=argv[++i];
            if(!decimal(&s,&cols)||*s||cols<12||cols>160) {err_text("pifetch: width must be 12..160\n");sys_exit(2);}
        } else { err_text("pifetch: unknown option; see --help\n"); sys_exit(2); }
    }
    if(cols>160) cols=160;
    wide=graphics && cols>=52;
    version_fields(); uptime_field(); memory_fields(); storage_field();
    package_field(); network_fields(); battery_field();
    draw(); sys_exit(0);
}
