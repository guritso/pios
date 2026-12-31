/* Fixed NOR backup protocol. Only the separately linked installer may
 * continue with a signed trial after both reads have been acknowledged. */
#include "usbio.h"
#include "boot/vita/board.h"
#include "recovery_ui.h"
#include <stdint.h>
#define MAGIC 0x31525650u /* PVR1 */
#define ACK 0x4b434150u /* PACK */
#define HELLO 0u
#define VERIFY 3u
#define DONE 4u
struct frame { uint32_t magic, phase, offset, crc; };
struct reply { uint32_t magic,phase,offset; };
static uint32_t crc_table[256];
static uint32_t chunk[REC_BLOCK/4];
static int lcd;
static void ui(enum rec_state state,uint32_t count,const char *detail)
{
    if(!lcd && recovery_lcd_present(recovery_frame(state,count,detail)))lcd=-1;
}
static void halt(enum rec_state stage,uint32_t count,const char *msg)
{
    ui(stage,count,msg);recovery_wait_unplug();
}
static int recv_reply(uint32_t phase,uint32_t offset)
{
    struct reply a;unsigned n=0,polls=20000000;
    uint32_t t=vita_boot_ms();
    while(n<sizeof a){
        n+=(unsigned)usb_read((uint8_t*)&a+n,sizeof a-n,USB_NOWAIT);
        if(! --polls || (uint32_t)(vita_boot_ms()-t)>10000u)return -1;
    }
    return a.magic==ACK && a.phase==phase && a.offset==offset ? 0:-1;
}
static int frame(uint32_t phase,uint32_t off,uint32_t crc)
{
    const struct frame h={MAGIC,phase,off,crc};
    return usb_write(&h,sizeof h)==sizeof h?0:-1;
}
static void crc_init(void)
{
    for(unsigned n=0;n<256;n++){
        uint32_t c=n;
        for(unsigned bit=0;bit<8;bit++)c=(c>>1)^((0u-(c&1u))&0xedb88320u);
        crc_table[n]=c;
    }
}
static uint32_t crc32(const uint8_t *p,unsigned n)
{
    uint32_t c=~0u;
    while(n--)c=(c>>8)^crc_table[(c^*p++)&255u];
    return ~c;
}
void probe_main(void)
{
    static const uint8_t ack[8] ALIGN(4)={0x7e,0,0x80,0,0,0xff,0x7f,0x7e};
    usb_init();if(usb_write(ack,8)!=8)for(;;){}
    lcd=recovery_lcd_init();ui(REC_WAIT,0,"NOR  |  4 MiB");
    uint32_t t=vita_boot_ms();unsigned polls=20000000;
    int c;
    while((c=usb_getchar(USB_NOWAIT))!=0){
        if(! --polls || vita_boot_ms()-t>30000u)halt(REC_ERROR,0,"HOST TIMEOUT");
    }
    if(frame(HELLO,REC_SIZE,(uint32_t)lcd)||recv_reply(HELLO,REC_SIZE))
        halt(REC_ERROR,0,"USB HANDSHAKE FAILED");
    crc_init();
    for(unsigned pass=1;pass<=2;pass++){
        enum rec_state st=pass==1?REC_READ1:REC_READ2;
        ui(st,0,pass==1?"Pass 1 of 2":"Pass 2 of 2");
        for(uint32_t off=0;off<REC_SIZE;off+=REC_BLOCK){
            const volatile uint32_t *source=(const void *)(NOR_MAP+off);
            for(unsigned k=0;k<REC_BLOCK/4;k++)chunk[k]=source[k];
            uint32_t crc=crc32((uint8_t*)chunk,REC_BLOCK);
            if(frame(pass,off,crc)||usb_write(chunk,REC_BLOCK)!=REC_BLOCK||
               recv_reply(pass,off+REC_BLOCK))halt(REC_ERROR,off,"HOST ACK / CRC FAILED");
            /* ACK is the only progress increment; screen is never speculative. */
            if(((off+REC_BLOCK)&0x3ffffu)==0)ui(st,off+REC_BLOCK,pass==1?"Pass 1 of 2":"Pass 2 of 2");
        }
    }
    ui(REC_VERIFY,REC_SIZE,"2 READS RECEIVED");
    if(frame(VERIFY,REC_SIZE,0)||recv_reply(VERIFY,REC_SIZE))
        halt(REC_ERROR,REC_SIZE,"READBACK MISMATCH");
#ifdef PIOS_USB_INSTALL
    extern void receive_kernel(int);
    receive_kernel(lcd);
#else
    ui(REC_DONE,REC_SIZE,"HOST SHA256 MATCH");
    (void)frame(DONE,REC_SIZE,0);
#endif
    recovery_wait_unplug();
}
/* Freestanding SDK's unsigned division assembly traps only on divisor zero.
 * All UI divisors are fixed nonzero constants. */
void _sig_intdiv(void){for(;;){}}
