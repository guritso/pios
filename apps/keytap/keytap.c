#include "user.h"
#include "pios/bin.h"
#include "pios/input.h"
#include "pios/keys.h"
#define VERSION "1.3.0"
PIOS_PACKAGE_VERSION(VERSION);

static unsigned ordinary_key(const char *s)
{
    static const struct {const char *name; unsigned code;} keys[] = {
        {"up",VITA_UP},{"down",VITA_DOWN},{"left",VITA_LEFT},{"right",VITA_RIGHT},
        {"ok",VITA_OK},{"menu",VITA_SOFT_LEFT},{"back",VITA_SOFT_RIGHT},{"tab",VITA_DIAL},
        {"star",'*'},{"hash",'#'}
    };
    for(unsigned i=0;i<sizeof keys/sizeof *keys;i++)
        if(str_eq(s,keys[i].name))return keys[i].code;
    if(s[0]>='0'&&s[0]<='9'&&!s[1])return (unsigned)s[0];
    return 0;
}

static unsigned keycode(const char *s)
{
    if (str_eq(s,"red")) return INPUT_RED;
    if(s[0]=='f' && s[1]=='n' && s[2]=='+') {
        unsigned key=ordinary_key(s+3);
        return key?INPUT_FN|key:0;
    }
    return ordinary_key(s);
}

static int wake_option;
static int activity(int fd) { return wake_option ? sys_ioctl(fd,UINPUTIO_ACTIVITY,0) : 0; }

static int printable(const unsigned char *s,unsigned n)
{
    for(unsigned i=0;i<n;i++)if(s[i]<32||s[i]>126)return 0;
    return 1;
}
static int type_bytes(int fd,struct uinput_text *req,const unsigned char *s,
                      unsigned n,int paced,unsigned *sent)
{
    if(!printable(s,n))return -EINVAL_;
    for(unsigned i=0;i<n;i++){
        req->codepoint=s[i];int rc;unsigned stalled=0;
        do{
            rc=sys_ioctl(fd,UINPUTIO_TEXT,req);
            if(rc==-EAGAIN_)svc3(SYS_SLEEP_MS,32,0,0);
        }while(rc==-EAGAIN_&&++stalled<156);
        if(rc)return rc;
        ++*sent;
        rc=activity(fd);if(rc)return rc;
        if(paced)svc3(SYS_SLEEP_MS,35,0,0);
    }
    return 0;
}

static int tap_one(int fd,unsigned key)
{
    uint16_t tap=(uint16_t)key;int rc;unsigned stalled=0;
    do{
        rc=sys_write(fd,&tap,sizeof tap);
        if(rc==-EAGAIN_)svc3(SYS_SLEEP_MS,32,0,0);
    }while(rc==-EAGAIN_&&++stalled<156);
    return rc==(int)sizeof tap?activity(fd):rc<0?rc:-EIO_;
}

/* A quoted key list uses a single shell argument, avoiding the resident
 * shell's small argv table. Parse twice so a typo cannot partially execute. */
static int seq_next(const char **arg,unsigned *key)
{
    const char *s=*arg;
    while(*s==' '||*s=='\t')s++;
    if(!*s){*arg=s;return 0;}
    char name[12];unsigned n=0;
    while(*s&&*s!=' '&&*s!='\t'){
        if(n+1>=sizeof name)return -EINVAL_;
        name[n++]=*s++;
    }
    name[n]=0;*arg=s;*key=keycode(name);
    return *key?1:-EINVAL_;
}

__attribute__((noreturn)) void _start(int argc,char **argv,char **envp)
{
    (void)envp;
    if(argc==2 && str_eq(argv[1],"--version")){put("keytap " VERSION "\n");sys_exit(0);}
    if(argc>=2 && (str_eq(argv[1],"--wake") || str_eq(argv[1],"--no-wake"))) {
        wake_option=str_eq(argv[1],"--wake");
        if(argc==2 && wake_option) {
            int fd=sys_open(UINPUT_DEVICE,O_WRONLY);
            int rc=fd<0?fd:activity(fd);
            if(fd>=0)sys_close(fd);
            if(rc){put_err(rc);err_text("\n");}
            sys_exit(rc?1:0);
        }
        --argc;++argv;
    }
    unsigned key=argc==2?keycode(argv[1]):0;
    int sequence=argc>=3&&str_eq(argv[1],"seq"),first=2;
    unsigned delay=100;
    if(sequence&&str_eq(argv[2],"--delay")){
        if(argc<5||!*argv[3]||!parse_u32(argv[3],&delay)||delay>0x7fffffffu){
            err_text("Invalid delay in milliseconds\n");sys_exit(2);
        }
        first=4;
    }
    int typing=argc>=3&&str_eq(argv[1],"type"),text=typing||(argc>=3&&str_eq(argv[1],"text"));
    int from_file=text&&argc==4&&str_eq(argv[2],"--file");
    int from_stdin=text&&argc==3&&str_eq(argv[2],"--stdin");
    if(!key&&!sequence&&(!text||(argc!=3&&!from_file))){put("Usage: keytap [--wake|--no-wake] up|down|left|right|ok|menu|back|tab|red|star|hash|0..9|fn+KEY\n       keytap [--wake] seq [--delay MS] KEY [KEY ...]\n       keytap [--wake] type|text \"TEXT\"\n       keytap [--wake] type|text --file PATH\n       keytap [--wake] type|text --stdin\n");sys_exit(argc==2&&str_eq(argv[1],"--help")?0:2);}
    unsigned total_keys=0;
    if(sequence){
        for(int i=first;i<argc;i++){
            const char *p=argv[i];unsigned k;int n;
            while((n=seq_next(&p,&k))>0)total_keys++;
            if(n<0){err_text("Invalid key in sequence\n");sys_exit(2);}
        }
        if(!total_keys){err_text("Empty sequence\n");sys_exit(2);}
    }
    if(text&&!from_file&&!from_stdin&&!printable((const unsigned char *)argv[2],text_len(argv[2]))){
        err_text("Printable ASCII only; use keytap ok for Enter.\n");sys_exit(2);
    }
    int fd=sys_open(UINPUT_DEVICE,O_WRONLY);
    if(fd<0){put_err(fd);err_text("\n");sys_exit(1);}
    if(sequence){
        int rc=0;unsigned sent=0;
        for(int i=first;i<argc&&!rc;i++){
            const char *p=argv[i];unsigned k;
            while(seq_next(&p,&k)>0){
                rc=tap_one(fd,k);if(rc)break;
                sent++;
                if(sent<total_keys&&delay)svc3(SYS_SLEEP_MS,delay,0,0);
            }
        }
        sys_close(fd);
        if(rc){put_err(rc);err_text("; stopped after ");put_uint(sent);err_text(" keys\n");sys_exit(1);}
        sys_exit(0);
    }
    if(text){
        struct uinput_text req;
        int rc=sys_ioctl(fd,UINPUTIO_TEXT_TARGET,&req.target);
        unsigned sent=0;
        if(!rc&&(from_file||from_stdin)){
            int in=from_file?sys_open(argv[3],O_RDONLY):0;
            if(in<0)rc=in;
            else{
                unsigned char buf[128];int n;
                while(!rc&&(n=sys_read(in,buf,sizeof buf))>0)
                    rc=type_bytes(fd,&req,buf,(unsigned)n,typing,&sent);
                if(!rc&&n<0)rc=n;
                if(from_file)sys_close(in);
            }
        }else if(!rc)rc=type_bytes(fd,&req,(const unsigned char *)argv[2],text_len(argv[2]),typing,&sent);
        sys_close(fd);
        if(rc){put_err(rc);err_text("; stopped after ");put_uint(sent);err_text(" characters\n");sys_exit(1);}
        sys_exit(0);
    }
    int rc=tap_one(fd,key);
    sys_close(fd);
    if(rc){put_err(rc);err_text("\n");sys_exit(1);}
    sys_exit(0);
}
