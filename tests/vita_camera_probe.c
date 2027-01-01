#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../drivers/media/vita_camera_probe.h"
#include "../drivers/media/vita_camera_capture.h"

#define APB 0x8b0000a8u
#define GATES 0x80800088u
#define MCLK 0x8d200038u
#define CLK_EN 0x8b000040u
#define GPIO 0x8a000180u
#define PD 16u
#define I2C 0x86000000u
#define REV 0x07000000u
struct model {
    uint32_t apb,mclk,en,gpio[7],i2c[8],rail[4];
    int sensor,timeout,busy,fail_rail,sf;
    unsigned started,addr,reg,writes,time,attempts;
    uint32_t dcam[0x140/4],ahb,rst,route[5];
    uint8_t *buffer;
    unsigned table_writes,capture,behavior,syncs,fail_write,capture_calls,skip,control;

};
static const uint32_t rails[]={0x82001438u,0x8200143cu,0x82001484u,0x82001488u};
static const uint32_t route[]={0x8c00015c,0x8c000170,0x8c000164,0x20500160,0x8d200040};
#define DMA 0x14080000u
static uint32_t rd(void *ctx,uint32_t a)
{
    struct model *m=ctx;
    if(a==0x20500080)return m->ahb;
    if(a==0x20500040)return m->rst;
    if(a==0x80001008)return 0;
    if(a==0x80001004)return (m->dcam[8]?1u<<6:0);
    for(unsigned i=0;i<5;i++)if(a==route[i])return m->route[i];
    if(a>=0x20200000&&a<0x20200140){assert(m->ahb&2);return m->dcam[(a-0x20200000)/4];}
    if(a==APB)return m->apb;
    if(a==MCLK)return m->mclk;
    if(a==CLK_EN)return m->en;
    if(a==0x8c000124u)return 0x2008u|(m->sf?0x200000u:0u);
    if(a==0x8c000130u)return 0x2074;
    if(a==0x8c000134u)return 0x2000;
    if(a==0x8c000138u)return 0x2014;
    if(a>=GPIO && a<=GPIO+0x18)return m->gpio[(a-GPIO)/4];
    if(a>=I2C && a<I2C+32)return m->i2c[(a-I2C)/4] | (a==I2C? REV:0);
    assert(!"unexpected MMIO read");
    return 0;
}
static void wr(void *ctx,uint32_t a,uint32_t v)
{
    struct model *m=ctx;
    ++m->writes;
    if(a==0x20501080){assert(v==2);m->ahb|=v;return;}
    if(a==0x20502080){assert(v==2);m->ahb&=~v;return;}
    if(a==0x20501040){assert(v==6);m->rst|=v;memset(m->dcam,0,sizeof m->dcam);return;}
    if(a==0x20502040){assert(v==6);m->rst&=~v;return;}
    for(unsigned i=0;i<5;i++)if(a==route[i]){
        uint32_t mask=i<3?0x30u:i==3?3u:7u;
        assert(!((m->route[i]^v)&~mask));m->route[i]=v;return;
    }
    if(a>=0x20200000&&a<0x20200140){
        assert(m->ahb&2);unsigned i=(a-0x20200000)/4;
        m->dcam[i]=v;
        if(i==0x104/4)m->dcam[i]&=~0x400000u; /* pulse may self-clear */
        if(i==9)m->dcam[8]&=~v;
        if(i==0&&(v&0x20u)){
            assert(v==(0x20u|m->control));
            assert((m->syncs&1u)&&m->table_writes==GC6153_PAIRS);
            ++m->capture_calls;
            assert(m->dcam[0x40/4]==DMA+CAMERA_Y_OFFSET&&m->dcam[0x44/4]==DMA+CAMERA_UV_OFFSET);
            assert(m->dcam[0x100/4]==0x701&&m->dcam[0x104/4]==m->skip&&m->dcam[0x10c/4]==0x013f01df);
            assert(m->route[0]==0x2020&&m->route[1]==0x2020&&m->route[2]==0x2020);
            if(m->behavior!=1){
                for(unsigned j=0;j<CAMERA_PIXELS;j++){
                    if(m->behavior!=3||j<CAMERA_W)m->buffer[CAMERA_Y_OFFSET+j]=(uint8_t)(m->behavior==9&&m->capture_calls==1?127:j>>7);
                    m->buffer[CAMERA_UV_OFFSET+j]=(uint8_t)(j>>8);
                }
                if(m->behavior==2)m->buffer[CAMERA_Y_OFFSET+CAMERA_PIXELS]^=1;
                m->dcam[8]=m->behavior==4?1u<<6:1u<<4;
                m->dcam[0x13c/4]=m->behavior==4?0x12345678u:0x87654321u;
            }
        }
        return;
    }
    if(a==APB+0x1000){assert(!(v&~GATES));m->apb|=v;return;}
    if(a==APB+0x2000){assert(!(v&~GATES));m->apb&=~v;return;}
    if(a==MCLK){assert(!((v^m->mclk)&~0x707u));m->mclk=v;return;}
    if(a==CLK_EN){assert(!((v^m->en)&~4096u));m->en=v;return;}
    if(a>=GPIO && a<=GPIO+0x18){
        unsigned i=(a-GPIO)/4;
        assert(i==0||i==1||i==2||i==6);
        assert(!((v^m->gpio[i])&~PD));m->gpio[i]=v;return;
    }
    assert(a>=I2C && a<I2C+32);
    unsigned i=(a-I2C)/4;
    if(i==4){
        assert(v==1);m->i2c[0]=0;m->i2c[1]=0x40;
        m->started=0;return;
    }
    if(i==6){m->i2c[i]=(m->i2c[i]&~7u)|(v&7u);return;}
    if(i!=1){m->i2c[i]=v;return;}
    if(v&1u){m->i2c[0]&=~1u;return;}
    unsigned flags=v&63u,b=v>>8;
    assert(m->i2c[2]==0x004a0032u);
    assert(m->i2c[0]&16u);
    assert((m->apb&GATES)==GATES);
    assert((m->en&4096u) && !(m->rail[0]&1u) && !(m->rail[2]&1u));
    assert((m->rail[1]&255u)==0xa0 && (m->rail[3]&255u)==0xa0);
    assert(!(m->gpio[0]&PD));
    if(m->timeout){m->i2c[0]&=~1u;m->i2c[1]=0x80;return;}
    m->i2c[0]|=1u;m->i2c[1]=0;
    if(flags==0x20u){m->started=1;return;}
    if(flags==0x10u){m->started=0;m->i2c[6]|=0x20u;return;}
    if(flags==4u && m->started==1){
        assert(b==0x86||b==0x87||b==0x80||b==0x81);
        ++m->attempts;m->addr=b>>1;m->started=(b&1u)?3:2;
        assert((m->mclk&0x707u)==(m->addr==0x43?0x102u:0x302u) || (m->capture&&m->addr==0x40&&(m->mclk&0x707u)==0x102u));
        if(m->sensor<0||(m->sensor==SP0821?m->addr!=0x43:m->addr!=0x40))
            m->i2c[1]=0x40;
        return;
    }
    if(flags==4u && m->started==2){
        assert((m->addr==0x43&&b==2)||(m->addr==0x40&&(b==0xf0||b==0xf1||m->capture)));
        m->reg=b;m->started=4;return;
    }
    if(flags==4u && m->started==4){
        assert(m->capture&&m->addr==0x40&&(m->mclk&0x707u)==0x102u);
        if(m->fail_write && m->table_writes==4){m->i2c[1]=0x40;return;}
        assert(m->reg==(m->table_writes&255u)&&b==(m->table_writes^0x55u));
        m->table_writes++;m->started=5;return;
    }
    assert(flags==0xau && m->started==3);
    m->i2c[1]=(m->sensor==SP0821?0x9cu:m->reg==0xf0?0x61u:0x53u)<<8;
}
static int ar(void *ctx,uint32_t a,uint32_t *v)
{
    struct model *m=ctx;
    if(a==0x8200148cu){*v=m->sf?0x200u:0u;return 0;}
    for(unsigned i=0;i<4;i++)if(a==rails[i]){*v=m->rail[i];return 0;}
    assert(!"unexpected ADI read");return -1;
}
static int aw(void *ctx,uint32_t a,uint32_t v)
{
    struct model *m=ctx;
    for(unsigned i=0;i<4;i++)if(a==rails[i]){
        ++m->writes;
        assert(!((v^m->rail[i])&~((i&1)?255u:1u)));
        if(i==3 && m->fail_rail && (v&255)==0xa0){m->fail_rail=0;return -1;}
        if((i&1) && (v&255u)!=0xa0u)assert(m->rail[i-1]&1u);
        m->rail[i]=v;return 0;
    }
    assert(!"unexpected ADI write");return -1;
}
static void delay(void *ctx,unsigned ms){((struct model *)ctx)->time+=ms;}
static void test(int sensor,int timeout,int busy,int fail)
{
    struct model m={.apb=0x800080u,.mclk=0x240054,.en=0x20,.gpio={0x220,0x101,0x220,0,0,0,0x410},
                    .i2c={0x1800,0x40,0x00400040,0,0,0,0},.rail={0x101,0x13c,0x401,0x23c},
                    .sensor=sensor,.timeout=timeout,.busy=busy,.fail_rail=fail,.sf=sensor!=SP0821};
    if(busy)m.i2c[0]|=16;
    struct model before=m;
    struct camera_io io={rd,wr,ar,aw,delay,&m};struct camera_probe_result result;
    int rc=vita_camera_probe(&io,&result);
    if(busy || fail)assert(rc==-4);
    else{
        assert(!rc);
        assert(result.matched==(sensor<0||timeout?0:sensor+1));
        if(sensor>=0 && !timeout)assert(result.candidate[sensor].reads==2);
    }
    assert(result.restore==0);
    assert(m.time<2000);
    assert(m.apb==before.apb && m.mclk==before.mclk && m.en==before.en);
    assert(!memcmp(m.gpio,before.gpio,sizeof m.gpio));
    assert(!memcmp(m.rail,before.rail,sizeof m.rail));
    assert((m.i2c[0]&0x7c98u)==(before.i2c[0]&0x7c98u));
    assert(m.i2c[2]==before.i2c[2]&&m.i2c[3]==before.i2c[3]&&((m.i2c[6]^before.i2c[6])&7u)==0);
}
static void syncbuf(void *ctx,void *b,size_t n,int after)
{
    struct model *m=ctx;assert(b==m->buffer&&n==CAMERA_DMA_BYTES);
    if(after)assert(!(m->ahb&2)&&!m->dcam[0]);
    else assert(!(m->syncs&1u));
    m->syncs++;
}
static void capture_test(unsigned behavior,int expected)
{
    static uint8_t buffer[CAMERA_DMA_BYTES] __attribute__((aligned(32)));
    uint8_t pairs[GC6153_PAIRS][2];
    for(unsigned i=0;i<GC6153_PAIRS;i++){pairs[i][0]=i;pairs[i][1]=i^0x55u;}
    struct model m={.apb=0x800080u,.mclk=0x240054,.en=0x20,.gpio={0x220,0x101,0x220,0,0,0,0x410},
                    .i2c={0x1800,0x40,0x00400040,0,0,0,0},.rail={0x101,0x13c,0x401,0x23c},
                    .sensor=GC6153,.sf=1,.capture=1,.behavior=behavior,.buffer=buffer,.skip=6,.control=4,
                    .route={0x2000,0x2000,0x2000,0x12340,0x45670},.ahb=1};
    if(behavior==5)m.fail_write=1;
    if(behavior==6)m.sensor=SP0821;
    if(behavior==7)m.ahb|=2;
    if(behavior==8)m.route[0]|=0x10;
    struct model before=m;
    struct camera_io io={rd,wr,ar,aw,delay,&m};struct camera_probe_result r;
    struct camera_capture_result c;
    struct camera_capture_config cfg={pairs,GC6153_PAIRS,buffer,DMA,syncbuf};
    assert(vita_camera_capture(&io,&r,&cfg,&c)==expected);
    assert(r.restore==0&&c.restore==0);
    assert(m.table_writes==(behavior==5?4:behavior==6?0:GC6153_PAIRS));
    if(behavior<5)assert(m.syncs==2);else if(behavior==9){assert(m.syncs==4&&c.attempts==2&&c.first_ymin==127&&c.first_ymax==127&&c.ymax>c.ymin);}else assert(!m.syncs);
    if(!behavior)assert(c.status==16&&c.yrows==CAMERA_H&&c.uvrows==CAMERA_H&&!c.guard&&c.ymin<c.ymax);
    if(behavior==2)assert(c.guard==2);
    assert(m.ahb==before.ahb&&m.rst==before.rst&&!memcmp(m.route,before.route,sizeof m.route));
    assert(m.apb==before.apb&&m.en==before.en&&m.mclk==before.mclk);
    assert(!memcmp(m.gpio,before.gpio,sizeof m.gpio)&&!memcmp(m.rail,before.rail,sizeof m.rail));
    assert(m.time<8000);
}
static void async_test(unsigned stop_phase)
{
    static uint8_t buffer[CAMERA_DMA_BYTES] __attribute__((aligned(32)));
    uint8_t pairs[GC6153_PAIRS][2];
    for(unsigned i=0;i<GC6153_PAIRS;i++){pairs[i][0]=i;pairs[i][1]=i^0x55u;}
    struct model m={.apb=0x800080u,.mclk=0x240054,.en=0x20,.gpio={0x220,0x101,0x220,0,0,0,0x410},
                    .i2c={0x1800,0x40,0x00400040,0,0,0,0},.rail={0x101,0x13c,0x401,0x23c},
                    .sensor=GC6153,.sf=1,.capture=1,.buffer=buffer,.skip=6,.control=4,
                    .route={0x2000,0x2000,0x2000,0x12340,0x45670},.ahb=1};
    struct model before=m;struct camera_io io={rd,wr,ar,aw,delay,&m};
    struct camera_board_session board={0};struct camera_probe_result r;
    struct camera_dcam_job dcam={0};struct camera_capture_result c={0};
    struct camera_capture_config cfg={pairs,GC6153_PAIRS,buffer,DMA,syncbuf};
    uint32_t now=0xffffff00u;
    assert(vita_camera_board_begin(&board,&io,&r,pairs,GC6153_PAIRS,now)==1);
    int rc=1;
    if(stop_phase!=1){
        for(unsigned i=0;i<500&&rc==1;i++){
            unsigned writes=m.table_writes;
            rc=vita_camera_board_poll(&board,now+=5);
            assert(m.table_writes-writes<=1);
        }
        assert(!rc&&m.table_writes==GC6153_PAIRS&&r.matched==2);
        if(stop_phase!=2){
            assert(vita_camera_frame_begin(&dcam,&io,&cfg,&c,now,6)==1);
            if(stop_phase==3)assert(vita_camera_frame_cancel(&dcam)==-29);
            else{
                assert(!vita_camera_frame_poll(&dcam,now+5)&&c.yrows==CAMERA_H&&c.uvrows==CAMERA_H);
                assert(!c.guard&&!c.restore&&m.syncs==2);
                /* Warm repeated frame reuses the sensor without rewriting
                   registers; DCAM still restores between frames. */
                memset(&c,0,sizeof c);m.skip=1;
                assert(vita_camera_frame_begin(&dcam,&io,&cfg,&c,now+10,1)==1);
                assert(!vita_camera_frame_poll(&dcam,now+15)&&c.yrows==CAMERA_H);
                assert(m.syncs==4&&m.capture_calls==2);
                /* A simulated warm error must restore the owned DCAM;
                   a one-skip retry may then acquire a new full frame. */
                memset(&c,0,sizeof c);m.behavior=4;
                assert(vita_camera_frame_begin(&dcam,&io,&cfg,&c,now+20,1)==1);
                m.behavior=1; /* nothing raised until the second poll */
                assert(vita_camera_frame_poll(&dcam,now+25)==1);
                m.dcam[8]=0x47;m.dcam[0x13c/4]=0x12345678u;
                assert(vita_camera_frame_poll(&dcam,now+32)==-25);
                assert(c.status==0x47&&c.elapsed==7&&c.poll_gap==7);
                assert(c.seen[0]==7&&c.seen[1]==7&&c.seen[2]==7&&!c.seen[3]&&!c.seen[4]);
                assert(!c.guard&&!c.restore&&!dcam.active&&board.active);
                assert(c.input_size==0x12345678u&&!m.dcam[0x13c/4]);
                memset(&c,0,sizeof c);m.behavior=0;m.skip=1;
                assert(vita_camera_frame_begin(&dcam,&io,&cfg,&c,now+45,1)==1);
                assert(!vita_camera_frame_poll(&dcam,now+50)&&c.yrows==CAMERA_H);
                assert(m.syncs==8&&m.capture_calls==4);

            }
        }
    }
    assert(!dcam.active&&!vita_camera_board_stop(&board)&&!board.active);
    assert(!r.restore&&!c.restore);
    assert(m.apb==before.apb&&m.en==before.en&&m.mclk==before.mclk);
    assert(!memcmp(m.gpio,before.gpio,sizeof m.gpio)&&!memcmp(m.rail,before.rail,sizeof m.rail));
    assert(m.ahb==before.ahb&&m.rst==before.rst&&!memcmp(m.route,before.route,sizeof m.route));
}
int main(void)
{
    test(SP0821,0,0,0);
    test(GC6153,0,0,0);
    test(-1,0,0,0);
    test(-1,1,0,0);
    test(SP0821,0,1,0);
    test(SP0821,0,0,1);
    capture_test(0,0);capture_test(1,-24);capture_test(2,-27);
    capture_test(3,-28);capture_test(4,-25);capture_test(5,-12);
    capture_test(6,-13);capture_test(7,-21);capture_test(8,-22);capture_test(9,0);
    for(unsigned i=0;i<4;i++)async_test(i);
    puts("Async GC6153: time wrap, power/settle/DMA cancellation, one bounded transfer per step, repeated frame and restoration PASS");
    puts("GC6153 capture model: full/timeout/guard/partial/error/write-failure/no-ID/busy/pad/settle-retry PASS");
    puts("Camera model: SP0821/GC6153, NACK, timeout, busy and rail failure; masked restoration/no sensor writes PASS");
}
