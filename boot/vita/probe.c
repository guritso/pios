/* Read-only except for separately built SR or sector trials. */
#include <stdio.h>
#include <string.h>
#include "common.h"
#include "syscode.h"
#include "board.h"
#include "sfc.h"
#include "sfc_poll.h"

static int query(unsigned op, unsigned addr, unsigned *out, unsigned split)
{
    if(op!=5 && op!=0x9f && op!=0x5a && op!=3 && op!=11 && op!=0x35) return -1;
    sfc_base_t *s=SFC_BASE;
    struct sfc_saved saved;
    sfc_poll_begin(&saved);
    s->cmd[0]=op;
    s->cmd[7]=0;
    s->type_info[0]=SFC_TYPEINFO(1,1,WRITE,0);
    if(op==3 || (split && (op==11 || op==0x5a))){
        s->cmd[1]=addr;
        s->type_info[0]|=SFC_TYPEINFO(1,3,WRITE,1)<<8;
        if(op!=3){
            s->cmd[2]=0;
            s->type_info[0]|=SFC_TYPEINFO(1,1,WRITE,0)<<16;
        }
    } else if(op==0x5a || op==11){
        s->cmd[1]=addr<<8;
        s->type_info[0]|=SFC_TYPEINFO(1,4,WRITE,1)<<8;
    }
    unsigned len=(op==5 || op==0x35)?1:op==0x9f?3:4;
    s->type_info[1]=(uint32_t)SFC_TYPEINFO(1,len,READ,0)<<24;
    s->type_info[2]=0;
    s->int_clr=1;
    s->soft_req|=1;
    unsigned timeout=100000;
    while(!(s->status&1)&&--timeout){}
    if(timeout) *out=s->cmd[7];
    sfc_poll_end(&saved);
    return timeout?0:-1;
}
static void inspect(void)
{
    unsigned id=0,sr=0,again=0,raw=0;
    if(query(5,0,&sr,0)||query(0x9f,0,&id,0)||query(0x9f,0,&again,0)){
        puts("PROBE SFC timeout");
        return;
    }
    printf("PROBE JEDEC=%06x repeat=%06x SR1=%02x\n",id>>8,again>>8,sr>>24);
    fflush(stdout);
    if(query(0x35,0,&raw,0)) return;
    printf("PROBE SR2=%02x\n",raw>>24);
    for(unsigned addr=0;addr<=36;addr+=36){
        unsigned slow,fast,separate;
        if(query(3,addr,&slow,0) || query(11,addr,&fast,0) ||
           query(11,addr,&separate,1)) return;
        printf("PROBE addr=%x mapped=%08x slow=%08x fast=%08x split=%08x\n",
               addr,REG32(NOR_MAP+addr),__builtin_bswap32(slow),
               __builtin_bswap32(fast),__builtin_bswap32(separate));
    }
    unsigned alt;
    if(query(0x5a,0,&raw,0) || query(0x5a,0,&alt,1)) return;
    printf("PROBE SFDP packed=%08x split=%08x\n",raw,alt);
    unsigned split=raw!=0x53464450;
    if(split && alt!=0x53464450) return;
    unsigned ptr=0;
    for(unsigned i=0;i<16;i+=4){
        if(query(0x5a,i,&raw,split)) return;
        printf("PROBE SFDP %02x=%08x\n",i,__builtin_bswap32(raw));
        if(i==12) ptr=__builtin_bswap32(raw)&0xffffff;
    }
    if(ptr<16 || ptr>0xffffbf) return;
    for(unsigned i=0;i<16;i++){
        if(query(0x5a,ptr+4*i,&raw,split)) return;
        printf("PROBE BFPT %02u=%08x\n",i+1,__builtin_bswap32(raw));
    }
}

void vita_probe(void)
{
    printf("PROBE chip=%08x map=%08x smc_id=%08x ahb=%08x\n",
        sys_data.chip_id,REG32(0x205000e0),REG32(0x20500168),REG32(0x205000b4));
    if(sys_data.chip_id!=0x65620001) return;
    static const unsigned regs[]={0,4,16,0x50,0x54,0x58,0x5c,0x80,0x84,0x94};
    for(unsigned i=0;i<sizeof regs/sizeof *regs;i++)
        printf("PROBE SMC %02x=%08x\n",regs[i],REG32(0x20000000+regs[i]));
    printf("PROBE CLK=%08x SFC=%08x timing=%08x sample=%08x\n",
        REG32(0x8b00004c),SFC_BASE->cmd_set,SFC_BASE->timing,SFC_BASE->rd_sample);
    printf("PROBE reset=%08x vector=%08x\n",REG32(NOR_MAP),REG32(NOR_MAP+36));
    fflush(stdout);
    printf("PROBE SFC_IEN=%08x status=%08x\n",SFC_IEN,SFC_BASE->status);
    inspect();
    puts("PROBE read complete");
#ifdef PIOS_SECTOR_TRIAL
    extern int sector_masked(uint8_t *);
    uint8_t hashes[64]={0};
    puts("PROBE scratch 393000");
    fflush(stdout);
    int rc=sector_masked(hashes);
    printf("PROBE scratch rc=%d\n",rc);
    for(unsigned i=0;i<64;i++){
        if(!(i%32)) printf("PROBE %s ",i?"after":"before");
        printf("%02x",hashes[i]);
        if(i%32==31) puts("");
    }
    fflush(stdout);
    if(rc<=-4 && rc>=-8) for(;;){}
#endif
#ifdef PIOS_SR_TRIAL
    extern int sr_trial(int (*)(unsigned,unsigned,unsigned *,unsigned),unsigned *);
    unsigned values[3];
    fflush(stdout);
    int rc=sr_trial(query,values);
    printf("PROBE SR before=%04x temporary=%04x final=%04x rc=%d\n",
           values[0],values[1],values[2],rc);
    if(rc==-2){
        puts("PROBE restore unconfirmed; power cycle required");
        fflush(stdout);
        for(;;){}
    }
#endif
    fflush(stdout);
}

#ifndef PIOS_NOR_DIAGNOSTIC
#include "drivers/power/power.h"
#include "drivers/power/battery_internal.h"
#include "drivers/media/sc6531e_fm.h"
#include "drivers/media/vita_camera_probe.h"
#include "drivers/media/vita_camera_capture.h"
#ifdef PIOS_NOR_V2
#include "camera.inc"
#if LIBC_SDIO
#error Camera diagnostic output must be USB host files, never SD
#endif
#endif
/* RAM diagnostic only. Sample the digital FM mux with both analog
 * outputs off. No speaker, microphone bias or headphone enables. */
static void digital_level(unsigned khz)
{
    static const struct { unsigned addr,mask,value; } gates[]={
        {0x8d2000b8,3,2},{0x8d2000bc,7,2},{0x8b0002d8,1u<<18,1u<<18},
        {0x8b0001c4,0x77c,0x764},{0x8b0000a8,1u<<28,1u<<28}
    };
    enum { N=sizeof gates/sizeof gates[0] };
    unsigned saved[N];
    for(unsigned i=0;i<N;i++){
        unsigned a=gates[i].addr;
        saved[i]=REG32(a);
        REG32(a)=(saved[i]&~gates[i].mask)|gates[i].value;
    }
#define VB(off) REG32(0x82003000u+(off))
    if(!(VB(0x18)&0xfe00) && !(REG32(0x8a002000)&15)){
        unsigned size=VB(0x10),mux=VB(0x3c),path=VB(0x80),gain=VB(0x84);
        unsigned sw=VB(0x18),mute=REG32(0x88002170);
        VB(0x10)=0x9f9f;
        VB(0x3c)=(mux&~3u)|1;
        VB(0x80)=path&~63u;
        VB(0x84)=0x1818;
        if((VB(0x3c)&3)==1){
            REG32(0x8b0001c4)|=24;
            REG32(0x88002170)=mute&~(1u<<21);
            sys_wait_ms(80);
            VB(0x18)=1u<<15;
            sys_wait_ms(40);
            VB(0x18)=0;
            int low=32767,high=-32768;
            unsigned changes=0;
            int last=0;
            for(unsigned bank=0;bank<2;bank++){
                VB(0x18)=1024|(bank<<9);
                for(unsigned i=0;i<160;i++){
                    int sample=(int16_t)VB(8);
                    (void)VB(12);
                    if(sample<low) low=sample;
                    if(sample>high) high=sample;
                    if((bank||i) && last!=sample) changes++;
                    last=sample;
                }
            }
            VB(0x18)=0;
            REG32(0x88002170)=mute;
            REG32(0x8b0001c4)&=~24u;
            printf("FM digital khz=%u min=%d max=%d changes=%u\n",khz,low,high,changes);
        } else puts("FM digital mux unavailable");
        VB(0x10)=size;
        VB(0x3c)=mux;
        VB(0x80)=path;
        VB(0x84)=gain;
        VB(0x18)=sw;
    } else puts("FM digital busy");
    for(unsigned i=N;i--;) REG32(gates[i].addr)=saved[i];
#undef VB
    fflush(stdout);
}

static void survey(void)
{
    struct fm_cal cal={0};
    int rc=sys_data.chip_id==0x65620001?fm_survey_open(&cal):-5;
    printf("FM open=%d RC=%d DC=%04x,%04x,%04x,%04x,%04x IQ=%08x\n",rc,cal.rc,
           cal.dc[0],cal.dc[1],cal.dc[2],cal.dc[3],cal.dc[4],cal.iq);
    fflush(stdout);
    if(!rc){
        printf("FM reference=%d target=%d final=%d\n",cal.reference,cal.reference-8,cal.final);
        for(unsigned i=0;i<64;i+=8){
            printf("FM RC %u:",i);
            for(unsigned j=i;j<i+8;j++) printf(" %u",cal.curve[j]);
            puts("");
        }
        fflush(stdout);
    }
    for(unsigned f=87500;!rc && f<=108000;f+=100){
        struct fm_sample s={0};
        rc=fm_measure(f,&s);
        printf("FM request=%u actual=%u status=%08x input=%u pilot=%08x offset=%08x rc=%d\n",
               f,s.khz,s.rssi_status,s.input,s.pilot,s.offset,rc);
        fflush(stdout);
    }
    if(!rc){
        struct fm_sample s={0};
        int found=fm_seek(87500,1,&s);
        printf("FM seek rc=%d khz=%u status=%08x\n",found,s.khz,s.rssi_status);
        fflush(stdout);
        if(!found) digital_level(s.khz);
        static const unsigned compare[]={91700,95000,107900};
        for(unsigned i=0;i<3 && !rc;i++){
            rc=fm_measure(compare[i],&s);
            if(!rc) digital_level(s.khz);
        }
        if(!rc && found<0) rc=found;
    }
    fm_survey_close();
    printf("PROBE FM end rc=%d\n",rc);
    fflush(stdout);
}
static uint32_t cam_rd(void *ctx,uint32_t a)
{
    (void)ctx;return REG32(a);
}
static void cam_wr(void *ctx,uint32_t a,uint32_t v)
{
    (void)ctx;REG32(a)=v;
}
static int cam_adi_read(void *ctx,uint32_t a,uint32_t *v)
{
    (void)ctx;
    unsigned n=4096;
    while(!(REG32(0x82000004)&(1u<<21)) && --n){}
    if(!n)return -1;
    uint32_t off=a&0xfffu;
    REG32(0x82000008)=off;
    for(n=4096;n;n--){
        uint32_t got=REG32(0x8200000c);
        if((got>>16)==off){*v=got&0xffffu;return 0;}
    }
    return -1;
}
static int cam_adi_write(void *ctx,uint32_t a,uint32_t v)
{
    (void)ctx;
    unsigned n=4096;
    while((REG32(0x82000004)&(1u<<22)) && --n){}
    if(!n)return -1;
    REG32(a)=v&0xffffu;
    for(n=4096;n;n--)if(REG32(0x82000004)&(1u<<21))return 0;
    return -1;
}
static void cam_delay(void *ctx,unsigned ms){(void)ctx;sys_wait_ms(ms);}
#ifdef PIOS_NOR_V2
static uint8_t camera_dma[CAMERA_DMA_BYTES] __attribute__((aligned(32)));
static void camera_sync(void *ctx,void *buf,size_t n,int after)
{
    (void)ctx;(void)after;
    /* Start with no dirty cache lines. CPU does not touch DMA buffer
       while hardware runs; after stop invalidate stale lines. */
    clean_invalidate_dcache_range(buf,(uint8_t *)buf+n);
}
static int camera_save(void)
{
    /* The host file server may reject fopen; only stdout USB transport is
       required. Chunks are offset-ordered and validated by the host before
       any image is saved. Never print raw payload in the operator log. */
    static const char hex[]="0123456789abcdef";
    char line[2*256+1];
    for(unsigned off=0;off<2u*CAMERA_PIXELS;off+=256u){
        const uint8_t *b=camera_dma+(off<CAMERA_PIXELS?CAMERA_Y_OFFSET+off:CAMERA_UV_OFFSET+off-CAMERA_PIXELS);
        for(unsigned i=0;i<256;i++){
            line[2*i]=hex[b[i]>>4];line[2*i+1]=hex[b[i]&15u];
        }
        line[512]=0;
        if(printf("CAMERA chunk %u %s\n",off,line)<0 || fflush(stdout))return -31;
    }
    return 0;
}
#endif
static void camera_survey(int frame)
{
    struct camera_probe_result report={0};
    struct camera_io io={cam_rd,cam_wr,cam_adi_read,cam_adi_write,cam_delay,0};
    int rc=-4;
#ifdef PIOS_NOR_V2
    struct camera_capture_result cap={0};
    const struct camera_capture_config cfg={gc6153_mode0,GC6153_PAIRS,camera_dma,(uint32_t)(uintptr_t)camera_dma,camera_sync};
    if(sys_data.chip_id==0x65620001u && frame){
        rc=vita_camera_capture(&io,&report,&cfg,&cap);
        printf("CAMERA capture stage=%u writes=%u rc=%d irq=%08x status=%08x elapsed=%u\n",cap.stage,cap.writes,cap.result,cap.irq,cap.status,cap.elapsed);
        printf("CAMERA frame rows=%u/%u range=%u..%u/%u..%u guard=%u restore=%u sum=%08x\n",cap.yrows,cap.uvrows,cap.ymin,cap.ymax,cap.uvmin,cap.uvmax,cap.guard,cap.restore,cap.checksum);
        printf("CAMERA sampling=%08x extra_warmup=%u attempts=%u first_range=%u..%u/%u..%u\n",cap.sampling,cap.extra_warmup,cap.attempts,cap.first_ymin,cap.first_ymax,cap.first_uvmin,cap.first_uvmax);
        printf("CAMERA ownership ahb=%08x reset=%08x irq_enable=%08x\n",cap.gate,cap.reset,cap.irq_enable);
        printf("CAMERA route before=%x,%x,%x,%x,%x after=%x,%x,%x,%x,%x ctrl=%x mode=%x size=%x crop=%x\n",
            cap.route_before[0],cap.route_before[1],cap.route_before[2],cap.route_before[3],cap.route_before[4],
            cap.route_after[0],cap.route_after[1],cap.route_after[2],cap.route_after[3],cap.route_after[4],
            cap.control,cap.mode,cap.size,cap.source);
        if(!rc){
            rc=camera_save();
            if(!rc)printf("CAMERA stream bytes=%u sum=%08x\n",2u*CAMERA_PIXELS,cap.checksum);
        }
    }else
#endif
    if(sys_data.chip_id==0x65620001u&&!frame)rc=vita_camera_probe(&io,&report);
    printf("CAMERA pad mclk=%08x pd=%08x scl=%08x sda=%08x apb=%08x clock=%08x enable=%08x sf=%04x stage=%u\n",
        report.pads[0],report.pads[1],report.pads[2],report.pads[3],report.apb,report.clock,report.enable,report.sf,report.stage);
    printf("CAMERA initial ctrl=%08x cama=%04x/%04x camd=%04x/%04x gpio52=%u\n",
        report.initial_ctrl,report.initial_rails[0],report.initial_rails[1],
        report.initial_rails[2],report.initial_rails[3],report.gpio52);
    for(unsigned i=0;i<2;i++){
        struct camera_candidate *c=report.candidate+i;
        printf("CAMERA candidate=%s result=%d reads=%u last=%02x:%02x\n",
            i?"GC6153":"SP0821",c->result,c->reads,c->last_reg,c->last_value);
    }
    printf("CAMERA restore bits=%04x rails=%04x/%04x/%04x/%04x apb=%08x clk=%08x en=%08x\n",
        report.restore_bits,report.final_rails[0],report.final_rails[1],report.final_rails[2],report.final_rails[3],
        report.final_apb,report.final_clock,report.final_enable);
    printf("CAMERA gpio before=%x,%x,%x,%x after=%x,%x,%x,%x\n",
        report.gpio_before[0],report.gpio_before[1],report.gpio_before[2],report.gpio_before[3],
        report.gpio_after[0],report.gpio_after[1],report.gpio_after[2],report.gpio_after[3]);
    printf("CAMERA bus before=%x,%x,%x,%x after=%x,%x,%x,%x\n",
        report.bus_before[0],report.bus_before[1],report.bus_before[2],report.bus_before[3],
        report.bus_after[0],report.bus_after[1],report.bus_after[2],report.bus_after[3]);
    printf("PROBE CAMERA end rc=%d match=%d restore=%d\n",rc,report.matched,report.restore);
    fflush(stdout);
}
int main(int argc,char **argv)
{
    if(argc==1 && !strcmp(argv[0],"fm")) survey();
    else if(argc==1 && !strcmp(argv[0],"camera")) camera_survey(0);
    else if(argc==1 && !strcmp(argv[0],"capture-camera")) camera_survey(1);
    else vita_probe();
    if(argc==1 && !strcmp(argv[0],"wdg60")){
        puts("PROBE starting watchdog");
        fflush(stdout);
        if(boot_watchdog(1)) puts("PROBE watchdog failed");
        else {
            unsigned start=sys_timer_ms();
            printf("PROBE watchdog armed ctrl=%04x\n",adi_read(0x82001048));
            fflush(stdout);
            for(unsigned i=1;i<=13;i++){
                sys_wait_ms(5000);
                printf("PROBE elapsed=%u high=%04x low=%04x\n",
                       sys_timer_ms()-start,adi_read(0x8200105c),adi_read(0x82001058));
                fflush(stdout);
            }
            puts("PROBE no reset after 65s");
        }
        fflush(stdout);
    }
    else {
        unsigned absent=0;
        do {
            sys_wait_ms(10);
        } while(!vita_unplugged(&absent,adi_read(0x82001000u+BAT_STATUS)));
        power_off();
    }
    for(;;){}
}

void lcd_appinit(void)
{
    sys_data.display.w2=sys_data.display.w1;
    sys_data.display.h2=sys_data.display.h1;
}

/* No keypad consumers in this RAM-only diagnostic. */
void keytrn_init(void) {}
#endif
