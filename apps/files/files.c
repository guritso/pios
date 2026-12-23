#define CLI_VERSION "1.0.1"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/keys.h"
#include "pios/input.h"
#include "../../drivers/video/font.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { W=160, H=128, ROWS=6, PREVIEW_BYTES=96 };
struct entry {char name[256]; int kind;};
static uint16_t pixels[H][W];
static uint16_t base,panel,border,ink,muted,accent,highlight,folder_color;
static struct entry entries[ROWS];
static char path[PROC_PATH]="/";
static char info_name[256], preview[PREVIEW_BYTES+1];
static unsigned first,focus,count;
static int more,dir_error,theme,info,info_error,info_size,device,preview_len,running=1;
static int fb=-1,input=-1;
enum { COPY=1,CUT };
static int clipboard_mode,menu,menu_focus,confirm,confirm_focus;
static char clipboard[PROC_PATH],delete_path[PROC_PATH],notice[40];
static int delete_kind;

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
    if(theme){base=0xe75d;panel=0xffff;border=0xc638;ink=0x18c4;muted=0x5aeb;accent=0x046e;highlight=0xbe7d;folder_color=0xbba3;}
    else {base=0x0844;panel=0x1929;border=0x32ac;ink=0xef7e;muted=0x9db6;accent=0x5e9c;highlight=0x234d;folder_color=0xf5a7;}
}
static void folder(int x,int y,uint16_t c) {
    rect(x+1,y,5,2,c);rounded(x,y+2,12,9,c);
    rect(x+1,y+4,10,1,blend(c,ink,10));
}
static void document(int x,int y,uint16_t c) {
    rect(x+2,y,7,11,c);rect(x+9,y+3,2,8,c);
    rect(x+4,y+5,5,1,panel);rect(x+4,y+7,5,1,panel);
}
static const char *error_label(int rc) {
    switch(-rc){
    case ENOENT_:return "Not found";
    case EACCES_:case EPERM_:return "Access denied";
    case EIO_:return "Storage I/O error";
    case ENODEV_:return "Storage unavailable";
    case ENOTDIR_:return "Not a directory";
    case ENAMETOOLONG_:return "Path too long";
    case EBUSY_:return "Busy";
    case EEXIST_:return "Already exists";
    case ENOTEMPTY_:return "Directory not empty";
    case EROFS_:return "Read-only location";
    case EXDEV_:return "Move unsupported";
    case ENOSPC_:return "Storage full";
    case EISDIR_:return "Select a file";
    case EMFILE_:return "Too many open files";
    default:return "Unable to open";
    }
}
static void header(const char *title) {
    rect(0,0,W,H,base);folder(6,3,folder_color);label(23,2,title,ink,22);
    rect(0,16,W,1,border);
}
static void path_label(void) {
    unsigned n=text_len(path);
    if(n<=24)label(6,18,path,muted,24);
    else {label(6,18,"~",muted,1);label(12,18,path+n-23,muted,23);}
}
static void footer(void){
    rect(0,115,W,1,border);
    char s[27]="";unsigned n=0;
    if(count){
        append_uint(s,&n,sizeof s,first+focus+1);
        s[n++]='/';s[n]=0;
        append_uint(s,&n,sizeof s,first+count);
        if(more&&n+1<sizeof s){s[n++]='+';s[n]=0;}
    }else copy_str(s,"0 items");
    if(notice[0])label(6,116,notice,muted,24);
    else {
        label(6,116,s,muted,14);
        if(clipboard_mode)label(91,116,clipboard_mode==CUT?"Cut":"Copied",accent,7);
    }
    if(first||more){
        rect(139,120,12,2,border);
        if(first)rect(139,119,4,4,accent);
        if(more)rect(147,119,4,4,accent);
    }
}
static void scan(void) {
    count=0;more=0;dir_error=0;
    int fd=sys_open(path,O_RDONLY|O_DIRECTORY);
    if(fd<0){dir_error=fd;return;}
    unsigned skipped=0;char name[256];int rc;
    while((rc=sys_getdents_full(fd,name,sizeof name))>0){
        if(str_eq(name,".")||str_eq(name,".."))continue;
        if(skipped<first){skipped++;continue;}
        if(count==ROWS){more=1;break;}
        copy_str(entries[count].name,name);entries[count++].kind=rc;
    }
    if(rc<0)dir_error=rc;
    sys_close(fd);
    if(focus>=count)focus=count?count-1:0;
}
static void browse(void) {
    header("Files");path_label();
    for(unsigned i=0;i<count;i++){
        int y=31+(int)i*14;
        rounded(4,y,152,14,i==focus?highlight:panel);
        if(i==focus)rect(4,y+2,2,10,accent);
        if(entries[i].kind==2)folder(10,y+2,folder_color);
        else document(10,y+2,muted);
        label(27,y+1,entries[i].name,ink,20);
    }
    if(!count)label(10,55,dir_error?error_label(dir_error):"Empty directory",muted,24);
    else if(dir_error)label(6,102,error_label(dir_error),ink,24);
    footer();
}
static void details(void) {
    header("File information");
    unsigned name_len=text_len(info_name);
    for(unsigned row=0;row<3&&row*24<name_len;row++){
        char part[25];unsigned j=0;
        while(j<24&&row*24+j<name_len){part[j]=info_name[row*24+j];j++;}
        part[j]=0;
        if(row==2&&name_len>72)part[23]='~';
        label(6,19+(int)row*12,part,ink,24);
    }
    int y=32+(int)((name_len>72?72:name_len)+23)/24*12;
    if(y>68)y=68;
    rect(6,y-3,148,1,border);
    if(device){label(6,y,"Device node",muted,24);return;}
    if(info_error){label(6,y,error_label(info_error),muted,24);return;}
    char size[27]="";unsigned n=0;
    if(info_size>=0){append_uint(size,&n,sizeof size,(unsigned)info_size);copy_str(size+n," B");}
    else copy_str(size,"Size unavailable");
    label(6,y,size,accent,24);
    if(preview_len>0){
        int line_y=y+14;
        unsigned j=0;char row[25];
        while(j<(unsigned)preview_len&&line_y<=115){
            unsigned k=0;
            while(j<(unsigned)preview_len&&k<24&&preview[j]!='\n'){
                char c=preview[j++];if(c!='\r')row[k++]=c=='\t'?' ':c;
            }
            if(j<(unsigned)preview_len&&preview[j]=='\n')j++;
            row[k]=0;label(6,line_y,row,muted,24);line_y+=12;
        }
    }else if(preview_len==0)label(6,y+15,"Empty file",muted,24);
    else label(6,y+15,"No text preview",muted,24);
}
static int writable_location(void) {
    return !str_eq(path,"/")&&!str_eq(path,"/bin")&&!str_eq(path,"/dev")&&
           !str_eq(path,"/proc")&&!(path[0]=='/'&&path[1]=='s'&&path[2]=='t'&&
           path[3]=='o'&&path[4]=='c'&&path[5]=='k'&&(path[6]==0||path[6]=='/'));
}
static int joined(char *out,const char *name) {
    unsigned n=text_len(path),m=text_len(name);
    if(n+m+(n>1?2:1)>PROC_PATH)return -ENAMETOOLONG_;
    copy_str(out,path);
    if(n>1)out[n++]='/';
    copy_str(out+n,name);
    return 0;
}
enum { MENU_INFO,MENU_COPY,MENU_CUT,MENU_PASTE,MENU_DELETE,MENU_COUNT };
static int action_available(unsigned i) {
    int writable=writable_location();
    if(i==MENU_PASTE)return writable&&clipboard_mode;
    if(!count)return 0;
    if(i==MENU_INFO)return 1;
    if(i==MENU_COPY)return entries[focus].kind!=2&&
        !str_eq(path,"/")&&!str_eq(path,"/dev")&&!str_eq(path,"/proc")&&!str_eq(path,"/bin");
    return writable;
}
static void menu_view(void) {
    header("File actions");
    if(count)label(6,18,entries[focus].name,muted,24);
    static const char *const actions[]={"Open / information","Copy","Cut","Paste here","Delete"};
    for(unsigned i=0;i<MENU_COUNT;i++){
        int y=32+i*16;
        rounded(5,y,150,15,i==(unsigned)menu_focus?highlight:panel);
        if(i==(unsigned)menu_focus)rect(5,y+2,2,11,accent);
        label(11,y+1,actions[i],action_available(i)?ink:muted,23);
    }
}
static void confirm_view(void) {
    header("Delete permanently?");
    unsigned len=text_len(delete_path),off=0;
    int y=19;
    while(off<len&&y<98){
        char line[27];unsigned n=0;
        while(off<len&&n<25)line[n++]=delete_path[off++];
        line[n]=0;label(5,y,line,ink,25);y+=12;
    }
    rounded(5,103,72,20,confirm_focus?panel:highlight);
    rounded(82,103,73,20,confirm_focus?highlight:panel);
    label(23,107,"Cancel",ink,6);
    label(100,107,"Delete",0xf38c,6);
}
static void result(int rc,const char *ok) {
    copy_str(notice,rc<0?error_label(rc):ok);
}
static void refresh(void) {
    scan();
    while(!count&&!dir_error&&first){first-=ROWS;focus=0;scan();}
}
static int goto_dir(const char *name) {
    int rc=sys_chdir(name);
    if(rc<0)return rc;
    rc=sys_getcwd(path,sizeof path);
    if(rc<0)return rc;
    first=focus=0;
    scan();
    return 0;
}
static void go_parent(void) {
    if(str_eq(path,"/")){running=0;return;}
    char old[PROC_PATH];copy_str(old,path);
    unsigned n=text_len(old);
    while(n>1&&old[n-1]!='/')n--;
    const char *child=old+n;
    int rc=goto_dir("..");
    if(rc<0){dir_error=rc;return;}
    /* Restore the folder's row when returning to its parent. */
    int fd=sys_open(path,O_RDONLY|O_DIRECTORY);
    if(fd<0)return;
    unsigned row=0,offset=0;char name[256];
    while(sys_getdents_full(fd,name,sizeof name)>0){
        if(str_eq(name,".")||str_eq(name,".."))continue;
        if(str_eq(name,child)){first=offset;focus=row;scan();break;}
        if(++row==ROWS){row=0;offset+=ROWS;}
    }
    sys_close(fd);
}
static void show_info(const char *name) {
    info=1;info_error=0;info_size=-1;preview_len=-1;
    copy_str(info_name,name);
    device=str_eq(path,"/dev");
    if(device)return; /* Opening device nodes can change device ownership. */
    int fd=sys_open(name,O_RDONLY);
    if(fd<0){info_error=fd;return;}
    int type=svc3(SYS_FDTYPE,fd,0,0);
    if(type!=FD_FAT&&type!=FD_VIRTUAL){sys_close(fd);device=1;return;}
    int num=sys_read(fd,preview,PREVIEW_BYTES);
    if(num>=0){
        preview[num]=0;
        int printable=1;
        for(int i=0;i<num;i++){
            unsigned char c=(unsigned char)preview[i];
            if((c<32&&c!='\t'&&c!='\n'&&c!='\r')||c>126){printable=0;break;}
        }
        if(printable)preview_len=num;
    }else info_error=num;
    info_size=sys_lseek(fd,0,SEEK_END_);
    sys_close(fd);
}
static void open_row(void) {
    if(!count)return;
    if(entries[focus].kind==2){
        unsigned n=text_len(path),m=text_len(entries[focus].name);
        if(n+m+(n>1?2:1)>sizeof path){dir_error=-ENAMETOOLONG_;return;}
        int rc=goto_dir(entries[focus].name);
        if(rc<0)dir_error=rc;
    }else show_info(entries[focus].name);
}
static void menu_select(void) {
    unsigned action=(unsigned)menu_focus;
    if(!action_available(action))return;
    menu=0;
    if(action==MENU_INFO){open_row();return;}
    if(action==MENU_PASTE){
        int rc=sys_move(clipboard,path,clipboard_mode==CUT);
        result(rc,rc==1?"Transfer queued":rc==2?"Source retained":"Pasted");
        if(rc==0&&clipboard_mode==CUT)clipboard_mode=0;
        /* Queued transfers are not called completed without verification. */
        if(rc==1&&clipboard_mode==CUT)clipboard_mode=0;
        refresh();return;
    }
    if(action==MENU_DELETE){
        int rc=joined(delete_path,entries[focus].name);
        if(rc<0){result(rc,"");return;}
        delete_kind=entries[focus].kind;confirm=1;confirm_focus=0;return;
    }
    int rc=joined(clipboard,entries[focus].name);
    if(rc<0){result(rc,"");return;}
    clipboard_mode=action==MENU_COPY?COPY:CUT;
    result(0,clipboard_mode==COPY?"Copied to clipboard":"Cut to clipboard");
}
static int key(unsigned k) {
    if(confirm){
        switch(k){
        case VITA_LEFT:case '4':confirm_focus=0;return 1;
        case VITA_RIGHT:case '6':confirm_focus=1;return 1;
        case VITA_SOFT_LEFT:case VITA_SOFT_RIGHT:confirm=0;return 1;
        case VITA_OK:case '5':
            confirm=0;
            if(confirm_focus){
                int rc=delete_kind==2?sys_rmdir(delete_path):sys_unlink(delete_path);
                result(rc,"Deleted");
                if(rc==0&&clipboard_mode&&str_eq(delete_path,clipboard))clipboard_mode=0;
                refresh();
            }
            return 1;
        default:return 0;
        }
    }
    if(menu){
        if(k==VITA_SOFT_RIGHT||k==VITA_SOFT_LEFT||k=='*'){menu=0;return 1;}
        if(k==VITA_UP||k=='2'){menu_focus=menu_focus?menu_focus-1:MENU_COUNT-1;return 1;}
        if(k==VITA_DOWN||k=='8'){menu_focus=menu_focus==MENU_COUNT-1?0:menu_focus+1;return 1;}
        if(k==VITA_OK||k=='5'){menu_select();return 1;}
        return 0;
    }
    if(info){
        if(k==VITA_SOFT_RIGHT||k==VITA_SOFT_LEFT||k==VITA_OK||k=='5'){info=0;return 1;}
        return 0;
    }
    notice[0]=0;
    switch(k){
    case VITA_UP:case '2':
        if(focus)focus--;
        else if(first){first-=ROWS;focus=ROWS-1;scan();}
        else return 0;
        return 1;
    case VITA_DOWN:case '8':
        if(focus+1<count)focus++;
        else if(more){first+=ROWS;focus=0;scan();}
        else return 0;
        return 1;
    case VITA_LEFT:case '4':
        if(!first)return 0;
        first-=ROWS;focus=0;scan();return 1;
    case VITA_RIGHT:case '6':
        if(!more)return 0;
        first+=ROWS;focus=0;scan();return 1;
    case VITA_OK:case '5':open_row();return 1;
    case VITA_DIAL:refresh();return 1;
    case '*':case VITA_SOFT_LEFT:menu=1;menu_focus=0;return 1;
    case VITA_SOFT_RIGHT:go_parent();return 1;
    default:return 0;
    }
}
static int present(void) {
    if(confirm)confirm_view();else if(menu)menu_view();else if(info)details();else browse();
    int rc;
    do {rc=svc3(SYS_IOCTL,fb,FBIO_WAIT_WRITABLE,100);}
    while(rc==-ETIMEDOUT_||rc==-EAGAIN_);
    if(rc<0)return rc;
    rc=sys_write(fb,pixels,sizeof pixels);
    return rc==(int)sizeof pixels?0:(rc<0?rc:-EIO_);
}
__attribute__((noreturn)) void _start(int argc,char **argv,char **envp) {
    env_init(envp);
    if(argc==2&&cli_info("files",argv[1],"files [--light|--dark] [DIRECTORY]\nGraphical file manager.",1))sys_exit(0);
    const char *dir=0;
    for(int i=1;i<argc;i++){
        if(str_eq(argv[i],"--light"))theme=1;
        else if(str_eq(argv[i],"--dark"))theme=0;
        else if(!dir&&argv[i][0]!='-')dir=argv[i];
        else{err_text("usage: files [--light|--dark] [DIRECTORY]");sys_exit(2);}
    }
    int rc=goto_dir(dir?dir:"/");
    if(rc<0){err_text("files: ");put_err(rc);err_text("\n");sys_exit(1);}
    fb=display_open("files");if(fb<0)sys_exit(1);
    input=sys_open("/dev/input0",O_RDONLY);
    if(input<0){sys_close(fb);put_err(input);sys_exit(1);}
    palette();rc=present();
    while(rc==0&&running){
        struct input_event e;
        int n=sys_read(input,&e,sizeof e);
        if(n!=(int)sizeof e){rc=n<0?n:-EIO_;break;}
        if(e.type==INPUT_PRESS&&key(e.key)&&running)rc=present();
    }
    sys_close(input);sys_close(fb);
    sys_exit(rc<0?1:0);
}
