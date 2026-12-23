#include "vt.h"
#include "../../drivers/video/font.h"

enum { BOLD=1, UNDERLINE=2, REVERSE=4 };
enum { TEXT, ESC, CSI, STR, STR_ESC, CHARSET };
/* Match the desktop background/panel/ink. ANSI colors are adjusted for contrast. */
static const uint16_t ansi[2][16]={
    {0x0844,0xf38d,0x6e2e,0xfda8,0x5e9c,0xd4da,0x5eb9,0xd6ba,
     0x9db6,0xfbb1,0x87f1,0xff70,0x9f1f,0xeddc,0x97fb,0xffff},
    {0x18c4,0xb8e3,0x0464,0x9362,0x046e,0x980e,0x04cb,0xad75,
     0x5aeb,0xd9c6,0x0586,0xb483,0x05b5,0xb214,0x05ef,0xffff}
};

static struct vt_page *page(struct vt *v){ return v->alternate?&v->alt:&v->main; }
static uint8_t bound(int n,int max){return (uint8_t)(n<0?0:n>max?max:n);}
static struct vt_cell blank(struct vt_cursor c){
    return (struct vt_cell){c.fg,c.bg,' ',c.attr&REVERSE};
}
/* A six-byte cell is not naturally word aligned. Use known-size halfword and
   byte copies rather than pulling in a general-purpose ARM ABI memcpy. */
static void cell_copy(volatile struct vt_cell *dst,const volatile struct vt_cell *src){
    dst->fg=src->fg;dst->bg=src->bg;dst->ch=src->ch;dst->attr=src->attr;
}
static void clear_row(struct vt_page *p,int y,int first,int last){
    struct vt_cell b=blank(p->cursor);
    for(int x=first;x<=last;x++) p->cells[y][x]=b;
}
static void init_page(struct vt *v,struct vt_page *p){
    p->cursor=(struct vt_cursor){v->fg,v->bg,0,0,0,0};
    p->saved=p->cursor;p->top=0;p->bottom=VT_ROWS-1;
    for(int y=0;y<VT_ROWS;y++)clear_row(p,y,0,VT_COLS-1);
}
void vt_init(struct vt *v,int light){
    *v=(struct vt){0};
    v->light=light!=0;
    v->fg=light?0x18c4:0xef7e;
    v->bg=light?0xffff:0x0844;
    v->visible=v->autowrap=v->dirty=1;
    init_page(v,&v->main);init_page(v,&v->alt);
}
void vt_scroll_live(struct vt *v){if(v->view){v->view=0;v->dirty=1;}}
void vt_scroll(struct vt *v,int lines){
    if(v->alternate)return;
    int delta=lines;
    if(delta>VT_HISTORY)delta=VT_HISTORY;
    if(delta< -VT_HISTORY)delta=-VT_HISTORY;
    int next=(int)v->view+delta;
    if(next<0)next=0;
    if(next>(int)v->count)next=(int)v->count;
    if((unsigned)next!=v->view){v->view=(unsigned)next;v->dirty=1;}
}
static void save_history(struct vt *v,struct vt_page *p){
    for(int x=0;x<VT_COLS;x++)cell_copy(&v->history[v->head][x],&p->cells[0][x]);
    v->head=(v->head+1)%VT_HISTORY;
    if(v->count<VT_HISTORY)v->count++;
    if(v->view && v->view<v->count)v->view++;
}
static void scroll_up(struct vt *v,struct vt_page *p,int a,int b,int n,int history){
    if(n>b-a+1)n=b-a+1;
    for(int i=0;i<n;i++){
        if(history&&!v->alternate&&a==0&&b==VT_ROWS-1)save_history(v,p);
        for(int y=a;y<b;y++)for(int x=0;x<VT_COLS;x++)cell_copy(&p->cells[y][x],&p->cells[y+1][x]);
        clear_row(p,b,0,VT_COLS-1);
    }
}
static void scroll_down(struct vt_page *p,int a,int b,int n){
    if(n>b-a+1)n=b-a+1;
    for(int y=b;y>=a+n;y--)for(int x=0;x<VT_COLS;x++)cell_copy(&p->cells[y][x],&p->cells[y-n][x]);
    for(int y=a;y<a+n;y++)clear_row(p,y,0,VT_COLS-1);
}
static void index_down(struct vt *v){
    struct vt_page *p=page(v);
    p->cursor.wrap=0;
    if(p->cursor.y==p->bottom)scroll_up(v,p,p->top,p->bottom,1,1);
    else if(p->cursor.y<VT_ROWS-1)p->cursor.y++;
}
static void index_up(struct vt *v){
    struct vt_page *p=page(v);
    p->cursor.wrap=0;
    if(p->cursor.y==p->top)scroll_down(p,p->top,p->bottom,1);
    else if(p->cursor.y)p->cursor.y--;
}
static void put_char(struct vt *v,uint8_t ch){
    struct vt_page *p=page(v);
    struct vt_cursor *c=&p->cursor;
    if(c->wrap&&v->autowrap){c->x=0;index_down(v);}
    c->wrap=0;
    p->cells[c->y][c->x]=(struct vt_cell){c->fg,c->bg,ch,c->attr};
    if(c->x+1<VT_COLS)c->x++;
    else if(v->autowrap)c->wrap=1;
}
static uint16_t rgb(unsigned r,unsigned g,unsigned b){
    return (uint16_t)(((r>>3)<<11)|((g>>2)<<5)|(b>>3));
}
static uint16_t palette(struct vt *v,unsigned n){
    static const uint8_t levels[6]={0,95,135,175,215,255};
    if(n<16)return ansi[v->light][n];
    if(n<232){n-=16;return rgb(levels[n/36],levels[(n/6)%6],levels[n%6]);}
    if(n<256){n=(n-232)*10+8;return rgb(n,n,n);}
    return v->fg;
}
static unsigned arg(struct vt *v,unsigned i,unsigned fallback){
    return i<v->argc&&v->params[i]?v->params[i]:fallback;
}
static void sgr(struct vt *v,struct vt_cursor *c){
    for(unsigned i=0;i<v->argc;i++){
        unsigned n=v->params[i];
        if(!n){c->fg=v->fg;c->bg=v->bg;c->attr=0;}
        else if(n==1)c->attr|=BOLD;
        else if(n==4)c->attr|=UNDERLINE;
        else if(n==7)c->attr|=REVERSE;
        else if(n==21||n==22)c->attr&=~BOLD;
        else if(n==24)c->attr&=~UNDERLINE;
        else if(n==27)c->attr&=~REVERSE;
        else if(n>=30&&n<=37)c->fg=palette(v,n-30);
        else if(n==39)c->fg=v->fg;
        else if(n>=40&&n<=47)c->bg=palette(v,n-40);
        else if(n==49)c->bg=v->bg;
        else if(n>=90&&n<=97)c->fg=palette(v,n-90+8);
        else if(n>=100&&n<=107)c->bg=palette(v,n-100+8);
        else if(n==38||n==48){
            uint16_t col;
            if(i+2<v->argc&&v->params[i+1]==5){
                unsigned k=v->params[i+2];if(k>255)k=255;
                col=palette(v,k);i+=2;
            }else if(i+4<v->argc&&v->params[i+1]==2){
                unsigned r=v->params[i+2],g=v->params[i+3],b=v->params[i+4];
                col=rgb(r>255?255:r,g>255?255:g,b>255?255:b);i+=4;
            }else break; /* Don't reinterpret malformed extended colors as new SGR. */
            if(n==38)c->fg=col;else c->bg=col;
        }
    }
}
static void reset_terminal(struct vt *v){
    unsigned light=v->light;
    vt_init(v,light);
}
static void private_mode(struct vt *v,int set){
    for(unsigned i=0;i<v->argc;i++){
        unsigned n=v->params[i];
        if(n==25)v->visible=set;
        else if(n==7)v->autowrap=set;
        else if(n==6){
            v->origin=set;struct vt_page *p=page(v);
            p->cursor.x=p->cursor.wrap=0;p->cursor.y=set?p->top:0;
        }
        else if(n==1048){
            struct vt_page *p=page(v);
            if(set)p->saved=p->cursor;else p->cursor=p->saved;
        }
        else if(n==47||n==1047||n==1049){
            if(set&&!v->alternate){
                if(n==1049)v->main.saved=v->main.cursor;
                init_page(v,&v->alt);v->alternate=1;v->view=0;
            }else if(!set&&v->alternate){
                v->alternate=0;
                if(n==1049)v->main.cursor=v->main.saved;
            }
        }
    }
}
static void csi(struct vt *v,uint8_t ch){
    if(v->overflow)return;
    struct vt_page *p=page(v);
    struct vt_cursor *c=&p->cursor;
    int n=(int)arg(v,0,1),mode=v->params[0],x=c->x,y=c->y;
    if(v->private_mode){if(ch=='h'||ch=='l')private_mode(v,ch=='h');return;}
    if(ch=='m'){sgr(v,c);return;}
    if(ch=='s'){p->saved=*c;return;}
    if(ch=='u'){*c=p->saved;return;}
    if(ch=='J'){
        if(mode==0){clear_row(p,y,x,VT_COLS-1);for(int i=y+1;i<VT_ROWS;i++)clear_row(p,i,0,VT_COLS-1);}
        else if(mode==1){for(int i=0;i<y;i++)clear_row(p,i,0,VT_COLS-1);clear_row(p,y,0,x);}
        else if(mode==2){for(int i=0;i<VT_ROWS;i++)clear_row(p,i,0,VT_COLS-1);}
        else if(mode==3){v->head=v->count=v->view=0;}
    }else if(ch=='K'){
        if(mode==0)clear_row(p,y,x,VT_COLS-1);
        else if(mode==1)clear_row(p,y,0,x);
        else if(mode==2)clear_row(p,y,0,VT_COLS-1);
    }else if(ch=='A')c->y=bound(y-n,VT_ROWS-1);
    else if(ch=='B'||ch=='e')c->y=bound(y+n,VT_ROWS-1);
    else if(ch=='C'||ch=='a')c->x=bound(x+n,VT_COLS-1);
    else if(ch=='D')c->x=bound(x-n,VT_COLS-1);
    else if(ch=='E'){c->x=0;c->y=bound(y+n,VT_ROWS-1);}
    else if(ch=='F'){c->x=0;c->y=bound(y-n,VT_ROWS-1);}
    else if(ch=='G'||ch=='`')c->x=bound(n-1,VT_COLS-1);
    else if(ch=='d')c->y=bound(n-1+(v->origin?p->top:0),v->origin?p->bottom:VT_ROWS-1);
    else if(ch=='H'||ch=='f'){
        c->x=bound((int)arg(v,1,1)-1,VT_COLS-1);
        c->y=bound(n-1+(v->origin?p->top:0),v->origin?p->bottom:VT_ROWS-1);
    }else if(ch=='r'){
        int a=n-1,b=(int)arg(v,1,VT_ROWS)-1;
        if(a>=0&&b<VT_ROWS&&a<b){
            p->top=a;p->bottom=b;c->x=0;c->y=v->origin?p->top:0;
        }
    }else if(ch=='S')scroll_up(v,p,p->top,p->bottom,n,1);
    else if(ch=='T')scroll_down(p,p->top,p->bottom,n);
    else if(ch=='L'&&y>=p->top&&y<=p->bottom)scroll_down(p,y,p->bottom,n);
    else if(ch=='M'&&y>=p->top&&y<=p->bottom)scroll_up(v,p,y,p->bottom,n,0);
    else if(ch=='P'||ch=='@'||ch=='X'){
        if(n>VT_COLS-x)n=VT_COLS-x;
        if(ch=='P'){
            for(int i=x;i<VT_COLS-n;i++)cell_copy(&p->cells[y][i],&p->cells[y][i+n]);
            clear_row(p,y,VT_COLS-n,VT_COLS-1);
        }else if(ch=='@'){
            for(int i=VT_COLS-1;i>=x+n;i--)cell_copy(&p->cells[y][i],&p->cells[y][i-n]);
            clear_row(p,y,x,x+n-1);
        }else clear_row(p,y,x,x+n-1);
    }else return;
    if(v->origin){
        if(c->y<p->top)c->y=p->top;
        if(c->y>p->bottom)c->y=p->bottom;
    }
    c->wrap=0;
}
static void control(struct vt *v,uint8_t ch){
    struct vt_cursor *c=&page(v)->cursor;
    if(ch=='\r'){c->x=c->wrap=0;}
    else if(ch=='\n'||ch=='\v'||ch=='\f')index_down(v);
    else if(ch=='\b'){if(c->x)c->x--;c->wrap=0;}
    else if(ch=='\t'){c->x=bound((c->x/8+1)*8,VT_COLS-1);c->wrap=0;}
}
static void utf_done(struct vt *v){
    uint32_t u=v->unicode;
    /* The shared bitmap font is ASCII. Keep line/box graphics legible, and
       represent unsupported codepoints as one cell, never garbage bytes. */
    uint8_t c='?';
    if(u==0x2500||u==0x2501||u==0x2504||u==0x2505||u==0x2508||u==0x2509)c='-';
    else if(u==0x2502||u==0x2503||u==0x2506||u==0x2507||u==0x250a||u==0x250b)c='|';
    else if(u>=0x250c&&u<=0x257f)c='+';
    else if(u==0x00a0)c=' ';
    else if(u>=0x2580&&u<=0x259f)c='#';
    put_char(v,c);
}
static void feed_byte(struct vt *v,uint8_t ch){
    if(v->state==STR||v->state==STR_ESC){
        if(ch==7||(v->state==STR_ESC&&ch=='\\')||ch==0x18||ch==0x1a)v->state=TEXT;
        else v->state=ch==27?STR_ESC:STR;
        return;
    }
    if(v->state==TEXT&&v->utfleft){
        if((ch&0xc0)==0x80){
            v->unicode=(v->unicode<<6)|(ch&63);
            if(!--v->utfleft)utf_done(v);
            return;
        }
        v->utfleft=0;put_char(v,'?');
    }
    if(ch==27){v->state=ESC;return;}
    if(ch==0x18||ch==0x1a){v->state=TEXT;return;}
    if(ch<32){control(v,ch);return;}
    if(v->state==ESC){
        v->state=TEXT;
        struct vt_page *p=page(v);
        switch(ch){
        case '[':v->state=CSI;v->argc=1;v->private_mode=v->overflow=0;
            for(unsigned i=0;i<16;i++)v->params[i]=0;
            break;
        case ']':case 'P':case '^':case '_':v->state=STR;break;
        case '(':case ')':case '*':case '+':case '#':v->state=CHARSET;break;
        case '7':p->saved=p->cursor;break;
        case '8':p->cursor=p->saved;break;
        case 'D':index_down(v);break;
        case 'E':p->cursor.x=0;index_down(v);break;
        case 'M':index_up(v);break;
        case 'c':reset_terminal(v);break;
        default:break;
        }
        return;
    }
    if(v->state==CHARSET){v->state=TEXT;return;}
    if(v->state==CSI){
        if(ch=='?'&&v->argc==1&&!v->params[0])v->private_mode=1;
        else if(ch>='0'&&ch<='9'){
            unsigned n=v->params[v->argc-1]*10u+(unsigned)(ch-'0');
            v->params[v->argc-1]=(uint16_t)(n>9999?9999:n);
        }else if(ch==';'){
            if(v->argc<16)v->argc++;else v->overflow=1;
        }else if(ch>=0x40&&ch<=0x7e){csi(v,ch);v->state=TEXT;}
        else v->overflow=1;
        return;
    }
    if(ch>=0x20&&ch<=0x7e)put_char(v,ch);
    else if(ch>=0xc2&&ch<=0xdf){v->unicode=ch&31;v->utfleft=1;}
    else if(ch>=0xe0&&ch<=0xef){v->unicode=ch&15;v->utfleft=2;}
    else if(ch>=0xf0&&ch<=0xf4){v->unicode=ch&7;v->utfleft=3;}
    else if(ch>=0x80)put_char(v,'?');
}
void vt_feed(struct vt *v,const void *bytes,unsigned len){
    const uint8_t *b=bytes;
    if(len)v->dirty=1;
    while(len--)feed_byte(v,*b++);
}
/* Exact reciprocal divide by 15 over the bounded channel sums (0..952). */
static unsigned div15(unsigned n){return (n*0x8889u)>>19;}
static uint16_t blend(uint16_t a,uint16_t b,unsigned alpha){
    unsigned r=div15((a>>11)*alpha+(b>>11)*(15-alpha)+7);
    unsigned g=div15(((a>>5)&63)*alpha+((b>>5)&63)*(15-alpha)+7);
    unsigned bl=div15((a&31)*alpha+(b&31)*(15-alpha)+7);
    return (uint16_t)((r<<11)|(g<<5)|bl);
}
static void draw_cell(uint16_t *pixels,int x,int y,struct vt_cell c,int cursor){
    if(c.attr&REVERSE){uint16_t a=c.fg;c.fg=c.bg;c.bg=a;}
    unsigned ch=c.ch>=32&&c.ch<=126?c.ch:'?';
    const uint8_t *g=glyphs[ch-32];
    for(int j=0;j<12;j++){
        uint16_t *dst=pixels+(y*12+j+4)*VT_WIDTH+x*6+2;
        for(int i=0;i<6;i++){
            unsigned alpha=g[j*3+i/2];alpha=i&1?alpha&15:alpha>>4;
            if((c.attr&BOLD)&&alpha>0&&alpha<15){alpha+=3;if(alpha>15)alpha=15;}
            if((c.attr&UNDERLINE)&&j==10)alpha=15;
            uint16_t fg=cursor?c.bg:c.fg,bg=cursor?c.fg:c.bg;
            dst[i]=alpha==0?bg:alpha==15?fg:blend(fg,bg,alpha);
        }
    }
}
void vt_render(struct vt *v,uint16_t *pixels){
    struct vt_page *p=page(v);
    /* 26 x 6 / 10 x 12. Two pixels of horizontal and four of vertical padding. */
    for(int y=0;y<VT_HEIGHT;y++)for(int x=0;x<VT_WIDTH;x++)pixels[y*VT_WIDTH+x]=v->bg;
    for(int y=0;y<VT_ROWS;y++){
        const struct vt_cell *row;
        int line=y-(int)(v->alternate?0:v->view);
        if(line<0)row=v->history[(v->head+VT_HISTORY+line)%VT_HISTORY];
        else row=p->cells[line];
        for(int x=0;x<VT_COLS;x++){
            struct vt_cell c=row[x];
            int cursor=v->visible&&(!v->view||v->alternate)&&p->cursor.y==y&&p->cursor.x==x;
            draw_cell(pixels,x,y,c,cursor);
        }
    }
    v->dirty=0;
}

void vt_preview(struct vt *v,uint16_t *pixels,char candidate,int chooser){
    if(candidate<32||candidate>126 || ((v->view||!v->visible)&&!chooser))return;
    struct vt_page *p=page(v);
    struct vt_cursor *c=&p->cursor;
    if(!chooser){
        /* An underlined preedit is input-method UI, not echoed terminal
         * output. Leave the real cursor where the PTY placed it. */
        int x=c->x,y=c->y;
        if(c->wrap&&v->autowrap&&y<p->bottom){
            draw_cell(pixels,x,y,p->cells[y][x],0);x=0;y++;
        }
        struct vt_cell preview={c->fg,c->bg,(uint8_t)candidate,(uint8_t)(c->attr|UNDERLINE)};
        draw_cell(pixels,x,y,preview,0);
        return;
    }
    int x=c->x*6+2,y=c->y*12+4;
    uint16_t bg=v->light?0x046e:0x5e9c;
    uint16_t fg=v->light?0xffff:0x0844;
    if(chooser){
        x=77;y=58;
        for(int j=y-4;j<y+16;j++)for(int i=x-6;i<x+12;i++){
            int edge=(j==y-4||j==y+15||i==x-6||i==x+11);
            pixels[j*VT_WIDTH+i]=edge?bg:v->bg;
        }
        fg=v->fg;bg=v->bg;
    }
    const uint8_t *g=glyphs[(unsigned)candidate-32];
    for(int j=0;j<12;j++)for(int i=0;i<6;i++){
        unsigned a=g[j*3+i/2];a=i&1?a&15:a>>4;
        pixels[(y+j)*VT_WIDTH+x+i]=blend(fg,bg,a);
    }
}
