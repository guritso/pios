#include "recovery_ui.h"
#include "drivers/video/font.h"
#define W 160
#define H 128
#define BG 0x08b0
#define TOP 0x0869
#define MUTED 0x9e5f
#define LINE 0x337a
#define WHITE 0xffff
#define CYAN 0x7fff
#define GREEN 0x87f0
#define ERROR 0xfde0
static uint16_t frame[W*H];
static void rect(unsigned x,unsigned y,unsigned w,unsigned h,uint16_t c)
{
    for(unsigned j=y;j<y+h && j<H;j++)
        for(unsigned i=x;i<x+w && i<W;i++)frame[j*W+i]=c;
}
static unsigned div15(unsigned x){return (x*0x8889u)>>19;}
static uint16_t blend(uint16_t bg,uint16_t fg,unsigned a)
{
    unsigned b=15-a;
    return (uint16_t)((div15((bg>>11)*b+(fg>>11)*a+7)<<11)
        |(div15(((bg>>5)&63)*b+((fg>>5)&63)*a+7)<<5)
        |div15((bg&31)*b+(fg&31)*a+7));
}
static void text(unsigned x,unsigned y,const char *s,uint16_t fg)
{
    for(;*s && x+6<=W;s++,x+=6){
        unsigned ch=(unsigned char)*s;
        const uint8_t *g=glyphs[(ch>=32&&ch<=126?ch:'?')-32];
        for(unsigned row=0;row<12&&y+row<H;row++)
            for(unsigned col=0;col<6;col+=2){
                uint8_t pair=g[row*3+col/2];
                unsigned i=(y+row)*W+x+col;
                frame[i]=blend(frame[i],fg,pair>>4);
                frame[i+1]=blend(frame[i+1],fg,pair&15);
            }
    }
}
static void digits(char *p,unsigned n,unsigned width)
{
    while(width){unsigned q=n/10;p[--width]=(char)('0'+n-q*10);n=q;}
}
static void center(unsigned y,const char *s,uint16_t color)
{
    unsigned n=0;
    while(s[n] && n<26) ++n;
    text(80-3*n,y,s,color);
}

const uint16_t *recovery_progress(enum rec_state state,uint32_t count,uint32_t size,const char *detail)
{
    int install=state>=REC_RX;
    int failed=state==REC_ERROR || state==REC_STOP;
    int done=state==REC_DONE || state==REC_PENDING;
    uint16_t accent=failed?ERROR:done?GREEN:CYAN;
    const char *label="Waiting for host";
    switch(state){
    case REC_READ1:label="Backing up NOR";break;
    case REC_READ2:label="Reading again";break;
    case REC_VERIFY:label="Comparing backups";break;
    case REC_DONE:label="Backup verified";break;
    case REC_ERROR:label="Backup failed";break;
    case REC_RX:label="Receiving kernel";break;
    case REC_AUTH:label="Checking signature";break;
    case REC_ERASE:label="Erasing slot";break;
    case REC_WRITE:label="Writing kernel";break;
    case REC_CHECK:label="Verifying kernel";break;
    case REC_PENDING:label="Ready for trial";break;
    case REC_STOP:label="Install stopped";break;
    default:break;
    }
    rect(0,0,W,H,BG);rect(0,0,W,22,TOP);
    text(8,5,"PiOS",WHITE);
    text(86,5,install?"USB INSTALL":"USB BACKUP",MUTED);
    rect(8,29,3,12,accent);text(16,29,label,WHITE);
    text(8,46,detail?detail:"",accent);
    if(size && size<=REC_SIZE && count<=size && !failed){
        unsigned pct=count*100/size;
        char percent[]="000%";
        digits(percent,pct,3);
        unsigned skip=pct<10?2:pct<100?1:0;
        text(128+skip*6,66,percent+skip,WHITE);
        char line[]="0000 / 0000 KiB";
        digits(line,count>>10,4);digits(line+7,size>>10,4);
        text(8,66,line,MUTED);
        rect(8,82,144,6,LINE);
        rect(8,82,count*144/size,6,accent);
    }else center(74,failed?"Check the host log":install?"Signed A/B update":"Read only",MUTED);
    rect(0,104,W,24,TOP);
    center(110,done?"Safe to disconnect":failed?"See host instructions":"Keep USB connected",accent);
    return frame;
}
const uint16_t *recovery_frame(enum rec_state state,uint32_t count,const char *detail)
{
    return recovery_progress(state,count,state==REC_WAIT?0:REC_SIZE,detail);
}
