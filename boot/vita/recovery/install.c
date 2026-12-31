/* Separate RAM target. The read-only agent never links this file or the SFC writer. */
#include "boot/vita/board.h"
#include "recovery_ui.h"
#include "usbio.h"

int vita_install(ab_read_at, const void *, uint32_t);
static uint8_t *const bundle=(void *)0x14100000;
static int read_bundle(const void *source,uint32_t off,uint8_t *dst,uint32_t n)
{
    const uint8_t *p=source;
    while(n--) *dst++=p[off++];
    return 0;
}
static int receive(void *dst,unsigned size)
{
    uint32_t start=vita_boot_ms();
    unsigned polls=20000000;
    for(unsigned n=0;n<size;){
        n+=usb_read((uint8_t *)dst+n,size-n,USB_NOWAIT);
        if(! --polls || vita_boot_ms()-start>10000u)return -1;
    }
    return 0;
}
static int reply(unsigned n)
{
    const uint32_t data[]={0x32494241u,n};
    return usb_write(data,sizeof data)==sizeof data?0:-1;
}
static void show(int lcd,enum rec_state state,unsigned n,unsigned size,const char *detail)
{
    if(!lcd) recovery_lcd_present(recovery_progress(state,n,size,detail));
}
/* Draw only after completed SFC transactions. Throttle full LCD redraws
 * without changing the commit/verification sequence or waiting on USB. */
static unsigned package_size, next_update;
static int panel;
static void progress(enum rec_state state,unsigned bank,unsigned n,unsigned total)
{
    if(panel || (n && n<total && n<next_update))return;
    show(panel,state,n,total,bank?"Slot B":"Slot A");
    next_update=n+32768;
}
void recovery_erased(unsigned bank,unsigned n)
{
    progress(REC_ERASE,bank,n,SLOT_SIZE);
    if(n==SLOT_SIZE)progress(REC_WRITE,bank,0,package_size);
}
void recovery_programmed(unsigned bank,unsigned n)
{
    if(n>package_size)return; /* Commit marker is outside the payload. */
    progress(REC_WRITE,bank,n,package_size);
    if(n==package_size)show(panel,REC_CHECK,0,0,bank?"Slot B":"Slot A");
}
void receive_kernel(int lcd)
{
    uint32_t h[2];
    if(reply(0)||receive(h,sizeof h)||h[0]!=0x32494241u||
       h[1]<=AB_HEADER||h[1]>SLOT_SIZE-AB_TRAILER)goto fail;
    for(unsigned n=0;n<h[1];){
        unsigned len=h[1]-n;
        if(len>REC_BLOCK)len=REC_BLOCK;
        if(receive(bundle+n,len))goto fail;
        n+=len;
        if(!(n&0xffff)||n==h[1]) show(lcd,REC_RX,n,h[1],"Signed A/B package");
        if(reply(n))goto fail;
    }
    /* Require an explicit commit after the last acknowledged byte. */
    uint32_t commit;
    if(receive(&commit,sizeof commit)||commit!=0x54494d43u)goto fail;
    package_size=h[1];
    panel=lcd;
    show(lcd,REC_AUTH,0,0,"Validating A/B slots");
    int bank=vita_install(read_bundle,bundle,h[1]);
    if(bank!=0&&bank!=1)goto fail;
    show(lcd,REC_PENDING,0,0,bank?"Slot B pending":"Slot A pending");
    reply(0xab000000u+bank);
    return;
fail:
    show(lcd,REC_STOP,0,0,"Check slot before retry");
    reply(0xffffffffu);
}
