#pragma once
#include "pios/keys.h"
#include "pios/multitap.h"

/* Common handset-to-terminal translation. The console and a PTY frontend
 * have separate editing/rendering state but must use the same layout. */
enum { KEY_HOLD_MS=550, KEY_REPEAT_MS=100, KEY_TAP_MS=400 };
static const char terminal_symbols[]="./-_|~:=@+#*,!?$%&()[]{}<>^;'\"\\";

static inline char terminal_tap(unsigned mode,int key,unsigned *pos)
{
    if(key=='1'){
        if(*pos>=sizeof terminal_symbols-1)*pos=0;
        return terminal_symbols[*pos];
    }
    char c=tap_char(mode,key,pos);
    if(c==key){*pos=0;c=tap_char(mode,key,pos);}
    return c;
}

/* Returns an ASCII control byte; -1 is an unmapped Ctrl combination. */
static inline int terminal_ctrl(unsigned key,int ctrl)
{
    if(key>=0x101&&key<=0x11f)return (int)(key-0x100);
    if(!ctrl)return 0;
    if(key>=0x161&&key<=0x17a)return (int)(key-0x160);
    switch(key){
    case VITA_UP:return 1;
    case VITA_DOWN:return 5;
    case '2':return 3;
    case '3':return 4;
    case '4':return 28;
    case '6':return 29;
    case '*':case VITA_SOFT_RIGHT:return 23;
    case '#':return 21;
    case '0':return 12;
    case '9':return 26;
    default:return -1;
    }
}

static inline unsigned terminal_nav(unsigned key)
{
    switch(key){
    case '2':return VITA_UP;
    case '4':return VITA_LEFT;
    case '6':return VITA_RIGHT;
    case '8':return VITA_DOWN;
    case '5':return VITA_OK;
    default:return key;
    }
}

static inline int terminal_defer(unsigned key,int ctrl,int nav,int green)
{
    return !ctrl&&(key==VITA_SOFT_RIGHT||key==VITA_UP||key==VITA_DOWN||key=='*'||
        (green&&key==VITA_DIAL)||(!nav&&key>='0'&&key<='9'));
}

static inline unsigned terminal_word_left(const char *text,unsigned pos)
{
    while(pos&&text[pos-1]==' ')--pos;
    while(pos&&text[pos-1]!=' ')--pos;
    return pos;
}

static inline unsigned terminal_word_right(const char *text,unsigned pos,unsigned used)
{
    while(pos<used&&text[pos]!=' ')++pos;
    while(pos<used&&text[pos]==' ')++pos;
    return pos;
}
