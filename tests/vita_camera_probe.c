#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../drivers/media/vita_camera_probe.h"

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
};
static const uint32_t rails[]={0x82001438u,0x8200143cu,0x82001484u,0x82001488u};
static uint32_t rd(void *ctx,uint32_t a)
{
    struct model *m=ctx;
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
        assert((m->mclk&0x707u)==(m->addr==0x43?0x102u:0x302u));
        if(m->sensor<0||(m->sensor==SP0821?m->addr!=0x43:m->addr!=0x40))
            m->i2c[1]=0x40;
        return;
    }
    if(flags==4u && m->started==2){
        assert((m->addr==0x43&&b==2)||(m->addr==0x40&&(b==0xf0||b==0xf1)));
        m->reg=b;m->started=4;return;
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
int main(void)
{
    test(SP0821,0,0,0);
    test(GC6153,0,0,0);
    test(-1,0,0,0);
    test(-1,1,0,0);
    test(SP0821,0,1,0);
    test(SP0821,0,0,1);
    puts("Camera model: SP0821/GC6153, NACK, timeout, busy and rail failure; masked restoration/no sensor writes PASS");
}
