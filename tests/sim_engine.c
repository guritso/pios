#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "drivers/sim/sim_engine.h"

enum { BASE=0x89000000u, GATE=0x8b0000a8u, SET=0x8b0010a8u,
       CLR=0x8b0020a8u, RS=0x8b001068u, RC=0x8b002068u, MUX=0x8b0001e0u,
       VOLT=0x82001444u, PD=0x82001448u, PD2=0x82001454u,
       RST=64, CLOCK=2048, IO_OFF=32768, GATE_MASK=(3u<<25)|4u, RESET_MASK=(1u<<20)|128u };
enum mode { GSM_CARD, ISO_CARD, EMPTY, NOISE, CARD_3V, T1, TIMEOUT, NULL_LOOP,
            BAD_BCD, PIN_BLOCK, PIN_OFF, OTHER_BUSY, CLEANUP_FAIL };
struct mock {
    unsigned mode,gate,mux,volt,pd,pd2,r[17],writes,commands,reset,highv,attempts,rail_on_attempt;
    unsigned apdu_n,apdu_body,cmd,selected_file,cla,read_index;
    uint8_t apdu[5],body[2],fifo[256];
    unsigned qn,qpos;
};
static void enqueue(struct mock *m,unsigned b){assert(m->qn<sizeof m->fifo);m->fifo[m->qn++]=(uint8_t)b;}
static void sw(struct mock *m,unsigned code){enqueue(m,code>>8);enqueue(m,code&255);}
static unsigned read(void *ctx,uint32_t a)
{
    struct mock *m=ctx;
    if(a==GATE)return m->gate;
    if(a==MUX)return m->mux;
    assert(a>=BASE&&a<=BASE+0x40&&!(a&3));
    if(a==BASE+4){
        assert(m->qpos<m->qn);
        unsigned b=m->fifo[m->qpos++];
        if(m->qpos==m->qn)m->qpos=m->qn=0;
        return b;
    }
    if(a==BASE+0x40)return m->qn-m->qpos;
    return m->r[(a-BASE)/4];
}
static void respond_header(struct mock *m)
{
    uint8_t *h=m->apdu;
    assert(h[0]==0 || h[0]==0xa0);
    assert(h[1]==0xa4 || h[1]==0xc0 || h[1]==0xb0);
    assert(!h[2]);
    m->commands++;m->cla=h[0];m->cmd=h[1];
    if(m->mode==TIMEOUT)return;
    if(m->mode==NULL_LOOP){for(unsigned i=0;i<9;i++)enqueue(m,0x60);return;}
    if(m->mode==ISO_CARD&&m->cla==0xa0){sw(m,0x6e00);return;}
    if(h[1]==0xa4){
        assert(h[3]==(h[0]==0?4:0)&&h[4]==2);
        /* One-byte acknowledgement, then acknowledge the remaining byte. */
        enqueue(m,0x5b);m->apdu_body=2;
    }else if(h[1]==0xc0){
        assert(h[3]==0);
        unsigned want=m->selected_file==0x2fe2?14:20;
        assert(h[4]==want);uint8_t answer[20]={0};
        if(m->selected_file==0x2fe2){answer[3]=10;answer[6]=4;answer[13]=0;}
        else if(m->selected_file==0x7f20){
            answer[6]=2;answer[18]=m->mode==PIN_BLOCK?0:3;
            if(m->mode==PIN_OFF)answer[13]=0x80;
        }else answer[6]=1;
        enqueue(m,0xc0);for(unsigned i=0;i<want;i++)enqueue(m,answer[i]);sw(m,0x9000);
    }else{
        assert(m->selected_file==0x2fe2 && h[3]==0 && h[4]==10);
        static const uint8_t test_bcd[]={0x98,0x10,0x32,0x54,0x76,0x98,0x10,0x32,0x54,0xf6};
        for(unsigned i=0;i<10;i++){
            enqueue(m,0x4f); /* inverse ACK for one byte */
            enqueue(m,m->mode==BAD_BCD&&i==8?0x5b:test_bcd[i]);
        }
        sw(m,0x9000);
    }
}
static void write(void *ctx,uint32_t a,uint32_t v)
{
    struct mock *m=ctx;m->writes++;
    if(a==SET){assert(!(v&~GATE_MASK));m->gate|=v;return;}
    if(a==CLR){assert(!(v&~GATE_MASK));m->gate&=~v;return;}
    if(a==RS){assert(v==RESET_MASK&&m->pd&1&&m->pd2&1);m->reset=1;return;}
    if(a==RC){assert(v==RESET_MASK&&m->reset);m->reset=0;return;}
    if(a==MUX){assert((v&~12u)==(m->mux&~12u));m->mux=v;return;}
    assert(a>=BASE&&a<=BASE+0x3c&&!(a&3));assert((m->gate&GATE_MASK)==GATE_MASK);
    unsigned old=m->r[(a-BASE)/4];
    if(a==BASE){
        assert(!(m->pd&1));
        if(m->apdu_body){
            unsigned index=2-m->apdu_body;
            m->body[index]=(uint8_t)v;
            if(--m->apdu_body)enqueue(m,0xa4);
            else{
                m->selected_file=(m->body[0]<<8)|m->body[1];
                assert(m->selected_file==0x3f00||m->selected_file==0x2fe2||m->selected_file==0x7f20);
                unsigned want=m->selected_file==0x2fe2?14:20;
                sw(m,(m->cla?0x9f00:0x6100)|want);
            }
        }else{
            assert(m->apdu_n<5);
            m->apdu[m->apdu_n++]=(uint8_t)v;
            if(m->apdu_n==5){respond_header(m);m->apdu_n=0;}
        }
        return;
    }
    if(a==BASE+0x18){
        if(v&16){m->qn=m->qpos=m->apdu_n=m->apdu_body=0;}
        if((v&RST)&&!(old&RST)){
            assert(!(m->pd&1)&&m->r[7]&CLOCK && !(v&IO_OFF));
            m->attempts++;
            if(m->mode==EMPTY || (m->mode==CARD_3V&&((m->volt&255)==60))) {}
            else if(m->mode==NOISE)enqueue(m,0x19);
            else if(m->mode==T1){enqueue(m,0x3b);enqueue(m,0x80);enqueue(m,1);enqueue(m,0x81);}
            else{enqueue(m,0x3b);enqueue(m,0);}
        }
    }
    m->r[(a-BASE)/4]=v;
}
static int aread(void *ctx,uint32_t a,uint32_t *v)
{
    struct mock *m=ctx;
    *v=a==PD?m->pd:a==PD2?m->pd2:m->volt;
    assert(a==PD||a==PD2||a==VOLT);
    return 1;
}
static int awrite(void *ctx,uint32_t a,uint32_t v)
{
    struct mock *m=ctx;m->writes++;
    assert(a==PD||a==VOLT);
    if(a==VOLT){
        assert(m->pd&1);
        assert((v&~255u)==(m->volt&~255u));
        assert((v&255u)==60 || (v&255u)==180 || (v&255u)==100);
        if((v&255u)==180)m->highv++;
        m->volt=v;
    }else{
        assert((v&~1u)==(m->pd&~1u));
        if(v&1){
            assert(!(m->r[6]&RST)&&!(m->r[7]&CLOCK)&&(m->r[6]&IO_OFF));
            if(m->mode==CLEANUP_FAIL)return 0;
        }else m->rail_on_attempt++;
        m->pd=v;
    }
    return 1;
}
static struct pios_sim_status run(unsigned mode,struct mock *m)
{
    *m=(struct mock){.mode=mode,.gate=0x204u,.mux=0xabcdececu,
                    .volt=0x1264,.pd=0x13,.pd2=mode==OTHER_BUSY?0:1};
    struct sim_io io={read,write,aread,awrite,m};
    struct pios_sim_status out;
    sim_engine_begin(&io,0xfffffff0u);
    for(unsigned ms=0;ms<22000;ms++){
        unsigned before=m->writes;
        sim_engine_tick(&io,0xfffffff0u+ms);
        assert(m->writes-before<=20); /* bounded scheduler slice */
        sim_engine_read(&out);
        if(out.state!=SIM_PROBING)break;
    }
    assert(out.version==1 && out.slot==1 && out.state!=SIM_PROBING);
    if(mode!=OTHER_BUSY&&mode!=CLEANUP_FAIL){
        assert(out.flags&SIM_POWER_OFF);
        assert(m->pd==0x13&&m->pd2==1&&m->volt==0x1264);
        assert(m->gate==0x204&&m->mux==0xabcdececu);
    }
    return out;
}
int main(void)
{
    struct mock m;struct pios_sim_status r;sim_engine_read(&r);assert(r.state==SIM_UNPROBED);
    r=run(GSM_CARD,&m);
    assert(r.state==SIM_READY && r.flags==(SIM_VALID_ATR|SIM_VALID_ICCID|SIM_POWER_OFF));
    assert(r.voltage_mv==1800 && r.atr_length==2 && r.convention==1);
    assert(r.pin_state==SIM_PIN_REQUIRED&&r.last_sw==0x9000&&m.commands==7);
    assert(!strcmp(r.iccid_suffix,"3456"));
    assert(m.highv==0&&m.attempts==1);
    r=run(ISO_CARD,&m);assert(r.state==SIM_READY&&r.pin_state==SIM_PIN_UNKNOWN&&m.commands==6);
    assert(!strcmp(r.iccid_suffix,"3456"));
    r=run(CARD_3V,&m);assert(r.state==SIM_READY&&r.voltage_mv==3000&&m.highv==1&&m.attempts==3);
    r=run(EMPTY,&m);assert(r.state==SIM_NO_ANSWER&&m.attempts==4&&m.commands==0&&m.highv==1);
    r=run(NOISE,&m);assert(r.state==SIM_BAD_ATR&&m.attempts==5&&m.highv==0&&m.commands==0);
    r=run(T1,&m);assert(r.state==SIM_PRESENT&&r.flags&SIM_VALID_ATR&&m.commands==0);
    r=run(TIMEOUT,&m);assert(r.state==SIM_PRESENT&&m.commands==1&&r.elapsed_ms<5000);
    r=run(NULL_LOOP,&m);assert(r.state==SIM_PRESENT&&m.commands==1&&r.elapsed_ms<1000);
    r=run(BAD_BCD,&m);assert(r.state==SIM_PRESENT&&!(r.flags&SIM_VALID_ICCID)&&!r.iccid_suffix[0]);
    r=run(PIN_BLOCK,&m);assert(r.state==SIM_READY&&r.pin_state==SIM_PIN_BLOCKED);
    r=run(PIN_OFF,&m);assert(r.state==SIM_READY&&r.pin_state==SIM_PIN_DISABLED);
    r=run(OTHER_BUSY,&m);assert(r.state==SIM_BUSY&&m.writes==0);
    r=run(CLEANUP_FAIL,&m);assert(r.state==SIM_IO_ERROR&&r.flags&SIM_CLEANUP_FAILED);
    struct sim_io io={read,write,aread,awrite,&m};
    unsigned before=m.writes;
    sim_engine_begin(&io,100);
    sim_engine_tick(&io,200);assert(m.writes==before);
    puts("SIM engine: GSM/ISO reads, masked ICCID, PIN state only, voltage retry, no RF/APDU writes, T=1, bad ATR/BCD/NULL/timeouts, busy, cleanup/fault, wraparound, bounded poll PASS");
}
