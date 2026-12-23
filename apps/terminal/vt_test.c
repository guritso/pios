/* Native parser and pixel rendering checks (no fake PTY). */
#include "vt.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static struct vt v;
static uint16_t frame[VT_WIDTH*VT_HEIGHT+2];
static void feed(const char *s){vt_feed(&v,s,(unsigned)strlen(s));}
static char ch(int x,int y){return (v.alternate?v.alt:v.main).cells[y][x].ch;}
static void parser(void){
    vt_init(&v,0);feed("abc\bX\r\nnext");
    assert(ch(0,0)=='a'&&ch(2,0)=='X'&&ch(0,1)=='n');
    feed("\033[");feed("3;5");feed("H!");assert(ch(4,2)=='!');
    feed("\033[7m\033[31mR\033[27m\033[0m");
    assert(v.main.cells[2][5].attr==4&&v.main.cells[2][5].fg!=v.fg);
    feed("\033[s\033[H\033[uZ");assert(ch(6,2)=='Z');
    feed("\033[2K");assert(ch(4,2)==' '&&ch(6,2)==' ');
    feed("\033[1;1H\033[38;2;255;0;0m\033[48;5;21mA");
    assert(v.main.cells[0][0].fg==0xf800&&v.main.cells[0][0].bg==0x001f);
    feed("\033[0m\033[7;7H\0337\033[1;2H\0338z");assert(ch(6,6)=='z');
    feed("\033]title containing ignored text\033");feed("\\");
    assert(ch(7,6)==' ');
    feed("\033[1049h"); /* non-private command must not enter alt */
    assert(!v.alternate);
    feed("\033[?1049h\033[?25lHello");assert(v.alternate&&!v.visible&&ch(0,0)=='H');
    feed("\033[2;1H\033[34mTOP\033[K");assert(ch(0,1)=='T');
    feed("\033[?1049l\033[?25h");assert(!v.alternate&&v.visible&&ch(6,6)=='z');
    feed("\033[2J\033[H\033[3J");assert(ch(0,0)==' '&&!v.count);
    feed("01234567890123456789012345");assert(v.main.cursor.x==25&&v.main.cursor.wrap);
    feed("a");assert(ch(0,1)=='a'&&v.main.cursor.x==1);
    feed("\033[999999;999999Hq");assert(ch(25,9)=='q');
    feed("\033[1;1H\033[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17HZ");
    assert(ch(0,0)=='Z');
    feed("\033[1;1H\033[2Jabcde\033[1;2H\033[2P");assert(ch(1,0)=='d');
    feed("\033[2@");assert(ch(1,0)==' '&&ch(3,0)=='d');
    feed("\033[1;1H\033[4X");assert(ch(3,0)==' '&&ch(4,0)=='e');
    feed("\033[2J\033[H\xE2");feed("\x94\x80!");assert(ch(0,0)=='-'&&ch(1,0)=='!');
    feed("\033[3;8r\033[8;1Hq\r\n");assert(ch(0,6)=='q');
    feed("\033[?6h\033[H");assert(v.main.cursor.y==2);
    feed("\033[?6l\033[r");
}
static void history(void){
    vt_init(&v,0);feed("first\r\n");
    for(int i=0;i<20;i++)feed("line\r\n");
    assert(v.count==12);
    vt_scroll(&v,999);assert(v.view==v.count);
    assert(v.history[(v.head+VT_HISTORY-v.view)%VT_HISTORY][0].ch=='f');
    feed("line\r\n");assert(v.view==v.count);
    vt_scroll(&v,-1);assert(v.view==v.count-1);
    vt_scroll_live(&v);assert(!v.view);
    for(int i=0;i<100;i++)feed("more\r\n");
    assert(v.count==VT_HISTORY);
    feed("\033[?1049h");
    for(int i=0;i<100;i++)feed("alt\r\n");
    assert(v.count==VT_HISTORY&&v.alternate);
    vt_scroll(&v,10);assert(!v.view);
    feed("\033[?1049l\033[3J");assert(!v.alternate&&!v.count);
}
static void pixels(void){
    for(int light=0;light<2;light++){
        vt_init(&v,light);
        feed("~ $ echo PiOS\r\nPiOS\r\n~ $ \033[31merror\033[0m\r\n");
        frame[0]=0x1234;frame[VT_WIDTH*VT_HEIGHT+1]=0x4321;
        vt_render(&v,frame+1);
        assert(frame[0]==0x1234&&frame[VT_WIDTH*VT_HEIGHT+1]==0x4321);
        assert(frame[1]==v.bg&&!v.dirty);
        unsigned fg=0,other=0;
        for(unsigned i=1;i<=VT_WIDTH*VT_HEIGHT;i++){
            if(frame[i]==v.fg)fg++;
            if(frame[i]!=v.bg)other++;
        }
        assert(fg&&other>fg);
        char path[80];snprintf(path,sizeof path,"build/terminal-vt-%s.ppm",light?"light":"dark");
        FILE *f=fopen(path,"wb");assert(f);
        fprintf(f,"P6\n%d %d\n255\n",VT_WIDTH,VT_HEIGHT);
        for(unsigned i=1;i<=VT_WIDTH*VT_HEIGHT;i++){
            uint16_t c=frame[i];fputc((c>>11)*255/31,f);fputc(((c>>5)&63)*255/63,f);fputc((c&31)*255/31,f);
        }
        fclose(f);
        vt_preview(&v,frame+1,'a',0);vt_preview(&v,frame+1,'?',1);
        assert(frame[0]==0x1234&&frame[VT_WIDTH*VT_HEIGHT+1]==0x4321);
        assert(ch(0,3)==' ');
        /* An underlined input-method preedit never fakes cursor advancement
         * or mutates cells before the PTY echoes the committed character. */
        vt_init(&v,light);feed("~ $ ");
        vt_render(&v,frame+1);vt_preview(&v,frame+1,'a',0);
        assert(v.main.cursor.x==4&&ch(4,0)==' ');
        unsigned normal=0,blank_next=0;
        for(unsigned y=4;y<16;y++)for(unsigned x=26;x<32;x++)
            if(frame[1+y*VT_WIDTH+x]==v.bg)normal++;
        for(unsigned y=4;y<16;y++)for(unsigned x=32;x<38;x++)
            if(frame[1+y*VT_WIDTH+x]==v.bg)blank_next++;
        assert(normal&&normal<72&&blank_next==72);
        for(unsigned x=26;x<32;x++)assert(frame[1+14*VT_WIDTH+x]==v.fg);
        feed("a");vt_render(&v,frame+1);
        assert(v.main.cursor.x==5&&ch(4,0)=='a');
    }
}
int main(void){parser();history();pixels();printf("VT parser, history, themes and bounds: PASS (%zu bytes state)\n",sizeof v);return 0;}
