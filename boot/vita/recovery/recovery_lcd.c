/* USB recovery only: isolated PIO LCD transport derived from the verified
 * early splash, using the same panel profile and backlight formula. This
 * does not alter normal boot, DMA, SD, NOR or persistent state. */
#include "boot/vita/board.h"
#include "recovery_ui.h"
#include "drivers/power/battery_internal.h"
#include "drivers/power/shutdown.h"
#define LCM_CMD(cmd,len) 0x80 | (len), (cmd)
#define LCM_DELAY(delay) 0x40 | ((delay)>>8 & 0x1f), ((delay)&0xff)
#define LCM_END 0
#include "vendor/fpdoom/fpdoom/lcd_vita_iv.h"
#define LCM(o) REG32(0x20800000u+(o))
#define ADI_FIFO 0x82000004u
#define WHTLED 0x8200153cu
#define WAIT_POLLS 100000u

uint32_t vita_boot_ms(void)
{
    uint32_t a = REG32(0x8100300cu), b = a;
    for (unsigned i=0; i<64; i++) {
        b=REG32(0x8100300cu);
        if (a==b) return b;
        a=b;
    }
    return b;
}
static int delay_ms(unsigned ms)
{
    uint32_t start=vita_boot_ms();
    /* Only the panel-mandated delay; bound the fallback if timer is stopped. */
    for (unsigned count=0; count<ms*200000u; count++)
        if ((uint32_t)(vita_boot_ms()-start)>=ms) return 0;
    return -1;
}
static int wait_mask(uint32_t reg,uint32_t mask,uint32_t wanted)
{
    for (unsigned i=0; i<WAIT_POLLS; i++)
        if ((REG32(reg)&mask)==wanted) return 0;
    return -1;
}
static int adi_read16(uint32_t reg,uint32_t *out)
{
    if(wait_mask(ADI_FIFO,1u<<21,1u<<21))return -1;
    uint32_t offset=reg&0xfff;
    REG32(0x82000008u)=offset;
    for(unsigned i=0;i<WAIT_POLLS;i++){
        uint32_t r=REG32(0x8200000cu);
        if(!(r>>31)){
            if((r>>16)!=offset)continue;
            *out=r&0xffff;return 0;
        }
    }
    return -1;
}
static int adi_write16(uint32_t reg,uint32_t value)
{
    if(wait_mask(ADI_FIFO,1u<<22,0))return -1;
    REG32(reg)=value&0xffff;
    return wait_mask(ADI_FIFO,1u<<21,1u<<21);
}
static int lcm_idle(void){return wait_mask(0x20800000u,2,0);}
static int send(unsigned idx,unsigned val)
{
    if(lcm_idle())return -1;
    *(volatile uint16_t *)(uintptr_t)(0x60000000u|(idx<<17))=(uint16_t)val;
    return 0;
}
static int recv(unsigned *val)
{
    if(lcm_idle())return -1;
    *val=*(volatile uint16_t *)(uintptr_t)0x60020000u&255u;
    return 0;
}
static int cmd_data(unsigned cmd,const uint8_t *v,unsigned n)
{
    if(send(0,cmd))return -1;
    for(unsigned i=0;i<n;i++)if(send(1,v[i]))return -1;
    return 0;
}
static int panel_init(void)
{
    const uint8_t *p=cmdVitaIV_init,*end=p+sizeof cmdVitaIV_init;
    while(p<end){
        unsigned a=*p++;
        if(!a)return 0;
        unsigned len=a&31;
        if((a>>5)==4){
            if(p>=end || len>(unsigned)(end-p-1))return -1;
            unsigned cmd=*p++;
            if(cmd_data(cmd,p,len))return -1;
            p+=len;
        }else if((a>>5)==2){
            if(p>=end || delay_ms((len<<8)|*p++))return -1;
        }else return -1;
    }
    return -1;
}
static int window(void)
{
    static const uint8_t col[]={0,0,0,127},row[]={0,0,0,159};
    return cmd_data(0x2a,col,sizeof col)||cmd_data(0x2b,row,sizeof row)||send(0,0x2c);
}
int recovery_lcd_init(void)
{
    if(REG32(0x8b00035c)!=0x36320000 || REG32(0x8b000360)!=0x53433635 ||
       REG32(0x8b000364)!=1)return -1;
    /* Only stock VITA mux entries set to the verified LCM function 0x2014.
     * Fixed allowlist, NOT arbitrary MMIO addresses read from unsigned NOR.
     * Match kernel's detected SPI1 mux and corresponding parallel pads. */
    static const uint16_t pins[]={
        0x138,0x13c,0x144,0x148,0x174,0x178,0x17c,0x180,
        0x184,0x188,0x18c,0x190,0x1a4
    };
    for(unsigned i=0;i<sizeof pins/sizeof pins[0];i++)
        REG32(0x8c000000u+pins[i])=0x2014;
    uint32_t wled;
    if(adi_read16(WHTLED,&wled))return -2;
    REG32(0x20501080u)=0x40; /* proven LCM AHB clock */
    LCM(0)=0;LCM(0x10)=1;LCM(0x14)=0xa50100;
    /* Exact kernel reset on a dark panel. Keep existing light off while drawing. */
    if(wled&1){
        uint32_t reg=0x8b000224u;
        for(unsigned i=0;i<3;i++){
            REG32(reg)=(REG32(reg)&~1u)|((i&1)^1u);
            if(delay_ms(32))return -3;
        }
    }
    if(lcm_idle())return -4;
    LCM(0x10)=1;LCM(0x14)=0x03de0ee6u; /* SDK worst timing */
    if(send(0,0x04))return -4;
    unsigned id=0, data;
    for(unsigned i=0;i<4;i++){
        if(recv(&data))return -4;
        id=(id<<8)|data;
    }
    if((id&0xffffff)!=0x7c89f0)return -5;
    LCM(0)=0x11110000u;
    if(lcm_idle())return -4;
    /* clk_rate=104 MHz with CPU 208 MHz, profile 150 ns (SDK formula). */
    if((REG32(0x8b00004cu)&3)==3)LCM(0x14)=0x037e0ee6u;
    if(panel_init())return -6;
    static const uint8_t mac[]={0};
    if(cmd_data(0x36,mac,1))return -6;
    return 0;
}

/* Full frame only during recovery, independent of the normal logo path.
 * Logical 160x128 landscape -> native 128x160 physical raster. */
int recovery_lcd_present(const uint16_t *pixels)
{
    LCM(0x10)=1;
    if(window())return -7;
    for(unsigned y=0;y<160;y++){
        for(unsigned x=0;x<128;x++){
            uint16_t pixel=pixels[(127-x)*160+y];
            if(send(1,pixel>>8)||send(1,pixel&255))return -7;
        }
    }
    if(window()||lcm_idle())return -7;
    LCM(0x10)=0x28;
    uint32_t wled;
    if(adi_read16(WHTLED,&wled))return -2;
    if((wled&0x1fu)!=16u && adi_write16(WHTLED,(wled&~0x1fu)|16u))return -2;
    return 0;
}

/* Only entered once the transport and all possible flash operations have
 * finished. USB suspend and host timeouts are not evidence of unplugging. */
void recovery_wait_unplug(void)
{
    unsigned absent=0;
    uint32_t status;
    for(;;){
        if(delay_ms(10) || adi_read16(0x82001000u+BAT_STATUS,&status) ||
           status==0xffff || (status & (1u<<2))){
            absent=0;
            continue;
        }
        if(++absent==3)break;
    }
    (void)vita_shutdown(adi_read16,adi_write16);
    /* Never reboot into a trial on a failed power-down. */
    for(;;){}
}
