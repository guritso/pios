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
const uint16_t *recovery_frame(enum rec_state state,uint32_t count,const char *detail)
{
    if(count>REC_SIZE)count=REC_SIZE;
    rect(0,0,W,H,BG);rect(0,0,W,23,TOP);rect(0,22,W,1,LINE);
    text(8,5,"PiOS | USB RECOVERY",WHITE);
    text(8,27,"NOR 4 MiB - READ ONLY",CYAN);
    const char *stage="WAITING FOR HOST";
    const char *footer="KEEP USB CONNECTED";
    uint16_t color=CYAN;
    switch(state){
    case REC_READ1:stage="READ 1/2 - BACKUP";break;
    case REC_READ2:stage="READ 2/2 - VERIFY";break;
    case REC_VERIFY:stage="HOST SHA256 CHECK";break;
    case REC_DONE:stage="VERIFIED - 2 MATCHES";footer="SAFE TO DISCONNECT";color=GREEN;break;
    case REC_ERROR:stage="TRANSFER FAILED";footer="NO NOR/SD WRITES";color=ERROR;break;
    default:break;
    }
    text(8,44,stage,color);
    text(8,59,detail?detail:"",MUTED);
    unsigned percent=(count>>12)*100u/1024u;
    /* 100% of each pass is not the same as host verification. */
    if(state==REC_WAIT)percent=0;
    char line[]="000%   0000/4096 KiB";
    digits(line,percent,3);digits(line+7,count>>10,4);
    text(8,74,line,WHITE);
    rect(8,90,144,9,LINE);rect(9,91,142,7,TOP);
    rect(9,91,(142u*percent)/100u,7,color);
    rect(0,108,W,20,TOP);text(8,111,footer,color);
    return frame;
}
