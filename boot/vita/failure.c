/* Executed from mapped NOR only after selection has stopped. The splash
 * leaves a full-panel window at (0,0) with RAMWR selected. No framebuffer,
 * flash commands, reboot loop or dependence on kernel/SD contents. */
#include "board.h"
#include "splash.h"
#include "drivers/video/font.h"

static int idle(void)
{
    for(unsigned n=0;n<100000;n++)
        if(!(REG32(0x20800000u)&2))return 1;
    return 0;
}

static void draw(unsigned reason)
{
    const char *lines[]={
        "PiOS  |  BOOT FAILED",
        reason==VITA_NO_BANK ? "No verified stable slot" :
        reason==VITA_WATCHDOG ? "Watchdog stop failed" : "Rollback failed",
        "USB recovery",
        "Power off, hold 1",
        "and connect USB"
    };
    if(!idle())return;
    REG32(0x20800010)=1;
    /* Native 128x160 in the console's landscape orientation. */
    for(unsigned x=0;x<160;x++){
        for(unsigned row=0;row<128;row++){
            unsigned y=127-row, i=y>>4;
            unsigned color=0;
            if(i>=1 && i<=5 && x>=8 && (y&15)<12){
                const char *s=lines[i-1];
                unsigned col=x-8;
                while(col>=6 && *s){++s;col-=6;}
                if(*s){
                    unsigned pair=glyphs[(unsigned)*s-32][(y&15)*3+col/2];
                    unsigned a=col&1?pair&15:pair>>4;
                    color=(a<<12)|(i==1?0:(a<<7)|(a<<1));
                }
            }
            if(!idle())return;
            *(volatile uint16_t *)0x60020000u=color>>8;
            if(!idle())return;
            *(volatile uint16_t *)0x60020000u=color&255;
        }
    }
    if(idle())REG32(0x20800010)=0x28;
}

void vita_boot_failure(unsigned reason)
{
    if(!VITA_TIMING->splash_status)draw(reason);
    for(;;)__asm__ volatile("nop");
}
