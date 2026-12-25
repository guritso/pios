/* Native SIM slot 1, SC6531E. The hardware sequence is based on the Vita
 * stock disassembly and the LoS-OS E-001..009 hardware observations.
 * This is a separate implementation of ISO 7816-3 T=0 and GSM 11.11.
 * No RF, PIN, SIM update, authentication, SMS or arbitrary APDU operation. */
#include <stdint.h>
#include <string.h>
#include "sim_engine.h"

enum {
    SIM_BASE=0x89000000u, TX=SIM_BASE, RX=SIM_BASE+4,
    INT_ENABLE=SIM_BASE+0x10, INT_CLEAR=SIM_BASE+0x14,
    CTL0=SIM_BASE+0x18, CTL1=SIM_BASE+0x1c, ETU=SIM_BASE+0x20,
    WATERMARK=SIM_BASE+0x24, ETU2=SIM_BASE+0x34, RX_BLOCK=SIM_BASE+0x3c,
    COUNT=SIM_BASE+0x40,
    GATE_READ=0x8b0000a8u, GATE_SET=0x8b0010a8u, GATE_CLEAR=0x8b0020a8u,
    RESET_SET=0x8b001068u, RESET_CLEAR=0x8b002068u,
    SLOT_MUX=0x8b0001e0u,
    LDO_V=0x82001444u, LDO_PD=0x82001448u, OTHER_LDO_PD=0x82001454u,
    /* Vita stock SIM0 gate (bits 25,26), shared-controller gate (LoS-OS
     * E-002 and Vita stock SIM1 callback). Both card supplies must be off
     * before borrowing these and pulsing the corresponding resets. */
    GATE_MASK=(3u<<25)|4u, RESET_MASK=(1u<<20)|0x80u,
    FIFO=64, RX_RESET=1u<<4, TX_RESET=1u<<5, RST=1u<<6,
    ACTIVE=1u<<7, RX_ON=1u<<9, TX_ON=1u<<10, IO_OFF=1u<<15, CLOCK=1u<<11,
    ATR_MAX=33, APDU_MAX=64, PROBE_LIMIT=20000, BYTE_LIMIT=2500,
};

enum phase {
    IDLE, ACQUIRE, RESET_RELEASE, LINE_INIT, FIFO_RELEASE, POWER_SETTLE,
    CLOCK_SETTLE, RST_RELEASE, ATR_WAIT, TX_GUARD, TX_FIFO_RELEASE, TX_SEND,
    TX_EMPTY, REPLY, DOWN_RESET, DOWN_CLOCK, DOWN_IO, DOWN_WAIT
};
enum command { SEL_MF, GET_MF, SEL_ICCID, GET_ICCID, READ_ICCID, SEL_GSM, GET_GSM };
enum receiving { PROC_BYTE, DATA_BYTE, SW2_BYTE };

static struct {
    struct pios_sim_status out;
    unsigned phase, done_state, retry, acquired, attempts, voltage_index, line_index, saw_noise;
    unsigned borrowed_gates, saved_mux, saved_voltage, mux_saved, voltage_saved, controller_ready;
    unsigned cleanup_tries, cleanup_failed;
    uint32_t start, due, deadline, atr_end;
    uint8_t atr[ATR_MAX], atr_n, guard, protocol, specific, speed;
    unsigned cla, command, rx_kind, expected, rx_n, remaining, tx_n, tx_done;
    unsigned tx_data, data_sent, ack_left, nulls, sw1;
    uint8_t header[5], tx_buf[5], iccid[10], reply[APDU_MAX];
} d={.out={.version=SIM_STATUS_VERSION,.slot=1}};

static uint32_t rd(const struct sim_io *io,unsigned a){return io->read(io->ctx,a);}
static void wr(const struct sim_io *io,unsigned a,unsigned v){io->write(io->ctx,a,v);}
static void bits(const struct sim_io *io,unsigned a,unsigned clr,unsigned set)
{wr(io,a,(rd(io,a)&~clr)|set);}
static int reached(uint32_t now,uint32_t end){return (int32_t)(now-end)>=0;}
static void wait_phase(unsigned phase,uint32_t now,unsigned ms){d.phase=phase;d.due=now+ms;}

/* ADI writes are read-modify-write on these two named SIM0 registers only.
 * Verification occurs before advancing to the next electrical stage. */
static int adi_bits(const struct sim_io *io,unsigned a,unsigned mask,unsigned val)
{
    uint32_t old,check;
    if(!io->adi_read(io->ctx,a,&old))return 0;
    unsigned next=(old&~mask)|(val&mask);
    return (next==old || io->adi_write(io->ctx,a,next)) &&
        io->adi_read(io->ctx,a,&check) && (check&mask)==(val&mask);
}

static void clear_private(void)
{
    /* Neither EF payload, ATR history nor subscriber identity survives
     * a probe; the ABI exposes only a length, convention and ICCID suffix. */
    volatile uint8_t *p=d.reply;
    for(unsigned i=0;i<sizeof d.reply;i++)p[i]=0;
    p=d.atr;for(unsigned i=0;i<sizeof d.atr;i++)p[i]=0;
    p=d.iccid;for(unsigned i=0;i<sizeof d.iccid;i++)p[i]=0;
}
static void finish(uint32_t now)
{
    clear_private();
    d.out.elapsed_ms=now-d.start;
    d.out.state=d.cleanup_failed?SIM_IO_ERROR:d.done_state;
    if(d.cleanup_failed)d.out.flags|=SIM_CLEANUP_FAILED;
    d.phase=IDLE;
}
static void release_gates(const struct sim_io *io)
{
    if(d.mux_saved){
        bits(io,SLOT_MUX,0xcu,d.saved_mux&0xcu);
        d.mux_saved=0;
    }
    if(d.borrowed_gates){wr(io,GATE_CLEAR,d.borrowed_gates);d.borrowed_gates=0;}
    d.acquired=0;d.controller_ready=0;
}
static void down(const struct sim_io *io,uint32_t now,unsigned state,unsigned retry)
{
    d.done_state=state;d.retry=retry;d.cleanup_tries=0;
    if(!d.controller_ready){release_gates(io);finish(now);return;}
    wr(io,INT_ENABLE,0);
    bits(io,CTL0,RST,0);
    wait_phase(DOWN_RESET,now,1);
}
static void atr_failed(const struct sim_io *io,uint32_t now,int noise)
{
    static const uint8_t masks[]={0,0,3,4,7};
    if(noise)d.saw_noise=1;
    /* Try the two default cold resets on silence; only a completely silent
     * 1.8 V attempt may fall back to the stock 3 V class. A card which
     * answered at 1.8 V must not be exposed to a higher voltage just because
     * an unsupported convention or corrupted ATR confused this driver. */
    unsigned can_retry=0;
    if(d.line_index+1<sizeof masks && (noise||d.line_index==0||d.saw_noise)){
        ++d.line_index;can_retry=1;
    }else if(!d.voltage_index&&!d.saw_noise){
        d.voltage_index=1;d.line_index=0;can_retry=1;
    }
    down(io,now,d.saw_noise?SIM_BAD_ATR:SIM_NO_ANSWER,can_retry);
}

/* Parse ISO 7816 ATR interface data incrementally. The first offered protocol
 * is the default protocol; no PPS or negotiated speed is attempted. */
static int atr_parse(void)
{
    unsigned n=d.atr_n;
    if(!n)return 0;
    if(d.atr[0]!=0x3b && d.atr[0]!=0x3f)return -1;
    if(n<2)return 0;
    unsigned y=d.atr[1]>>4, history=d.atr[1]&15, pos=2,group=1,tck=0,first=1;
    d.speed=0x11;d.guard=0;d.protocol=0;d.specific=0;
    for(;;){
        uint8_t td=0;
        for(unsigned bit=0;bit<4;bit++)if(y&(1u<<bit)){
            if(pos>=n)return 0;
            unsigned b=d.atr[pos++];
            if(bit==0 && group==1)d.speed=b;
            if(bit==2 && group==1)d.guard=b;
            if(bit==0 && group==2){d.specific=1;d.protocol=b&15;}
            if(bit==3)td=(uint8_t)b;
        }
        if(!(y&8))break;
        if(first && !d.specific){d.protocol=td&15;first=0;}
        if(td&15)tck=1;
        y=td>>4;group++;
    }
    unsigned total=pos+history+tck;
    if(total>ATR_MAX || n>total)return -1;
    if(n<total)return 0;
    if(tck){unsigned x=0;for(unsigned i=1;i<n;i++)x^=d.atr[i];if(x)return -1;}
    return 1;
}
static unsigned guard_ms(void)
{
    if(!d.guard || d.guard==255)return 3;
    return ((12u+d.guard)*2976u+25999u)/26000u+1u;
}
static void tx_begin(const uint8_t *p,unsigned n,uint32_t now)
{
    memcpy(d.tx_buf,p,n);d.tx_n=n;d.tx_done=0;
    wait_phase(TX_GUARD,now,guard_ms());
    d.deadline=now+500+guard_ms()*8;
}
static void issue(unsigned cmd,unsigned count,uint32_t now)
{
    d.command=cmd;d.rx_kind=PROC_BYTE;d.rx_n=d.data_sent=d.remaining=d.nulls=0;
    d.expected=count;d.tx_data=0;d.ack_left=0;
    memset(d.reply,0,sizeof d.reply);
    d.header[0]=(uint8_t)d.cla;d.header[2]=d.header[3]=0;
    if(cmd==SEL_MF || cmd==SEL_ICCID || cmd==SEL_GSM){
        d.header[1]=0xa4;d.header[3]=d.cla==0?4:0;
        d.tx_data=1;d.expected=2;
    }else if(cmd==READ_ICCID)d.header[1]=0xb0;
    else d.header[1]=0xc0;
    d.header[4]=(uint8_t)d.expected;
    tx_begin(d.header,5,now);
}
static int mask_iccid(const uint8_t *p,unsigned n)
{
    if(n!=10)return 0;
    char suffix[4]={0};unsigned digits=0;int filler=0;
    for(unsigned i=0;i<n;i++)for(unsigned j=0;j<2;j++){
        unsigned b=(p[i]>>(4*j))&15;
        if(b==15){filler=1;continue;}
        if(b>9||filler)return 0;
        suffix[digits&3]=(char)('0'+b);digits++;
    }
    if(digits<18||digits>20)return 0;
    for(unsigned i=0;i<4;i++)d.out.iccid_suffix[i]=suffix[(digits+i)&3];
    d.out.iccid_suffix[4]=0;return 1;
}
static unsigned good_sw(unsigned sw)
{return sw==0x9000 || (sw&0xff00u)==0x9100u;}
static unsigned present_state(void)
{return (d.out.flags&SIM_VALID_ICCID)?SIM_READY:SIM_PRESENT;}
static void complete_cmd(const struct sim_io *io,uint32_t now,unsigned sw)
{
    d.out.last_sw=sw;
    unsigned cmd=d.command,sw1=sw>>8,len=sw&255;
    if((good_sw(sw)||sw1==0x61||sw1==0x9f) && d.expected!=d.rx_n+d.data_sent){
        down(io,now,present_state(),0);return;
    }
    /* If GSM class A0 isn't supported, use the ISO UICC MF/ICCID route.
     * This remains a SELECT/GET RESPONSE/READ BINARY-only subset. */
    if(cmd==SEL_MF && d.cla==0xa0 && (sw==0x6e00 || sw==0x6d00)){
        d.cla=0;issue(SEL_MF,2,now);return;
    }
    if(cmd==SEL_MF || cmd==SEL_ICCID || cmd==SEL_GSM){
        if((sw1==0x9f || sw1==0x61) && len && len<=APDU_MAX){
            issue(cmd==SEL_MF?GET_MF:cmd==SEL_ICCID?GET_ICCID:GET_GSM,len,now);return;
        }
        if(good_sw(sw) && cmd!=SEL_GSM){
            issue(cmd==SEL_MF?SEL_ICCID:READ_ICCID,cmd==SEL_MF?2:10,now);return;
        }
        down(io,now,present_state(),0);return;
    }
    if(!good_sw(sw)){down(io,now,present_state(),0);return;}
    if(cmd==GET_MF){issue(SEL_ICCID,2,now);return;}
    if(cmd==GET_ICCID){
        /* GSM elementary transparent file, 10 bytes. ISO FCP is not
         * decoded for PIN state; the standard EF_ICCID has fixed length. */
        if(d.cla==0xa0&&(d.rx_n<14||d.reply[6]!=4||d.reply[13]!=0||
            d.reply[2]!=0||d.reply[3]!=10)){down(io,now,present_state(),0);return;}
        issue(READ_ICCID,10,now);return;
    }
    if(cmd==READ_ICCID){
        if(mask_iccid(d.reply,d.rx_n))d.out.flags|=SIM_VALID_ICCID;
        if(d.cla==0xa0){issue(SEL_GSM,2,now);return;}
        down(io,now,present_state(),0);return;
    }
    if(cmd==GET_GSM){
        if(d.rx_n>=19 && d.reply[6]==2)
            d.out.pin_state=(d.reply[13]&0x80)?SIM_PIN_DISABLED:
                (d.reply[18]&15)?SIM_PIN_REQUIRED:SIM_PIN_BLOCKED;
        down(io,now,present_state(),0);
    }
}
static void reply_byte(const struct sim_io *io,uint32_t now,unsigned b)
{
    d.deadline=now+BYTE_LIMIT;
    if(d.rx_kind==SW2_BYTE){complete_cmd(io,now,(d.sw1<<8)|b);return;}
    if(d.rx_kind==DATA_BYTE){
        if(d.rx_n>=APDU_MAX||d.rx_n>=d.expected){down(io,now,present_state(),0);return;}
        d.reply[d.rx_n++]=(uint8_t)b;
        if(!--d.remaining)d.rx_kind=PROC_BYTE;
        return;
    }
    if(b==0x60){if(++d.nulls>8)down(io,now,present_state(),0);return;}
    if((b&0xf0)==0x60||(b&0xf0)==0x90){d.sw1=b;d.rx_kind=SW2_BYTE;return;}
    unsigned ins=d.header[1],left=d.expected-d.rx_n-d.data_sent,n=0;
    if(b==ins||b==(ins^1u))n=left;
    else if(b==(ins^255u)||b==(ins^254u))n=left?1:0;
    if(!n||n>left){down(io,now,present_state(),0);return;}
    if(d.tx_data){
        unsigned id=d.command==SEL_MF?0x3f00:d.command==SEL_ICCID?0x2fe2:0x7f20;
        uint8_t body[2]={(uint8_t)(id>>8),(uint8_t)id};
        tx_begin(body+d.data_sent,n,now);d.data_sent+=n;
    }else{d.remaining=n;d.rx_kind=DATA_BYTE;}
}

/* No busy-loop: at most one hardware step or sixteen received bytes per
 * scheduler call. The global deadline bounds repeated NULL/procedure bytes. */
void sim_engine_tick(const struct sim_io *io,uint32_t now)
{
    if(d.phase==IDLE || !reached(now,d.due))return;
    if(d.phase<DOWN_RESET && reached(now,d.start+PROBE_LIMIT)){
        down(io,now,d.out.flags&SIM_VALID_ATR?present_state():SIM_IO_ERROR,0);
        return;
    }
    switch(d.phase){
    case ACQUIRE:{
        uint32_t p0,p1,v;
        if(!io->adi_read(io->ctx,LDO_PD,&p0)||!io->adi_read(io->ctx,OTHER_LDO_PD,&p1)||
           !io->adi_read(io->ctx,LDO_V,&v)){
            d.done_state=SIM_IO_ERROR;finish(now);break;
        }
        if(!(p0&1u)||!(p1&1u)){
            d.done_state=SIM_BUSY;finish(now);break;
        }
        d.out.flags|=SIM_POWER_OFF;d.saved_voltage=v;d.voltage_saved=1;
        d.borrowed_gates=GATE_MASK&~rd(io,GATE_READ);
        if(d.borrowed_gates)wr(io,GATE_SET,d.borrowed_gates);
        d.acquired=1;
        if((rd(io,GATE_READ)&GATE_MASK)!=GATE_MASK){
            down(io,now,SIM_IO_ERROR,0);break;
        }
        wr(io,RESET_SET,RESET_MASK);
        wait_phase(RESET_RELEASE,now,1);
        break;
    }
    case RESET_RELEASE:
        wr(io,RESET_CLEAR,RESET_MASK);
        d.saved_mux=rd(io,SLOT_MUX);d.mux_saved=1;
        bits(io,SLOT_MUX,0xcu,0); /* slot 1 / controller selector 0 */
        if(rd(io,SLOT_MUX)&0xcu){down(io,now,SIM_IO_ERROR,0);break;}
        d.controller_ready=1;
        wait_phase(LINE_INIT,now,1);
        break;
    case LINE_INIT:{
        static const unsigned line[]={0,0,3,4,7};
        d.attempts++;d.out.attempts=d.attempts;d.atr_n=0;
        wr(io,INT_ENABLE,0);wr(io,INT_CLEAR,0x1ff);
        wr(io,RX_BLOCK,(rd(io,RX_BLOCK)&0xff00u)|1u);
        wr(io,RX_BLOCK,rd(io,RX_BLOCK)&0xffu);
        bits(io,CTL1,0x1f00u,0x200u); /* 26 MHz / 8, 372 clocks per ETU */
        wr(io,ETU,2976);wr(io,ETU2,2976);
        wr(io,CTL0,(0x2003u^line[d.line_index])|IO_OFF|RX_RESET|TX_RESET);
        wr(io,WATERMARK,0);wr(io,SIM_BASE+0x28,0x505);wr(io,SIM_BASE+0x2c,0x802);
        wr(io,SIM_BASE+0x38,0x100);wr(io,SIM_BASE+0x30,0);
        wait_phase(FIFO_RELEASE,now,1);
        break;
    }
    case FIFO_RELEASE:
        bits(io,CTL0,RX_RESET|TX_RESET,0);
        if(!adi_bits(io,LDO_V,0xffu,d.voltage_index?180u:60u)){
            down(io,now,SIM_IO_ERROR,0);break;
        }
        d.out.flags&=~SIM_POWER_OFF;
        if(!adi_bits(io,LDO_PD,1u,0)){
            down(io,now,SIM_IO_ERROR,0);break;
        }
        wait_phase(POWER_SETTLE,now,2);break;
    case POWER_SETTLE:
        bits(io,CTL0,0,RX_ON|TX_ON|ACTIVE);bits(io,CTL1,0,CLOCK);
        wait_phase(CLOCK_SETTLE,now,1);break;
    case CLOCK_SETTLE:
        bits(io,CTL0,IO_OFF,0);wait_phase(RST_RELEASE,now,20);break;
    case RST_RELEASE:
        bits(io,CTL0,0,RST);d.deadline=now+300;d.atr_end=now+2000;
        wait_phase(ATR_WAIT,now,0);break;
    case ATR_WAIT:{
        unsigned budget=16,complete=0;
        while(budget--&&(rd(io,COUNT)&0x7fu)){
            unsigned b=rd(io,RX)&255u;
            if(d.atr_n==ATR_MAX){atr_failed(io,now,1);return;}
            d.atr[d.atr_n++]=(uint8_t)b;d.deadline=now+1200;
            int rc=atr_parse();
            if(rc<0){atr_failed(io,now,1);return;}
            if(rc>0){complete=1;break;}
        }
        if(complete){
            d.out.flags|=SIM_VALID_ATR;d.out.atr_length=d.atr_n;
            d.out.convention=d.atr[0]==0x3b?1:2;
            d.out.voltage_mv=d.voltage_index?3000:1800;
            if(d.protocol!=0 || (d.specific&&d.speed!=0x11)){
                down(io,now,SIM_PRESENT,0);break;
            }
            d.cla=0xa0;issue(SEL_MF,2,now);
        }else if(reached(now,d.deadline)||reached(now,d.atr_end))
            atr_failed(io,now,d.atr_n!=0);
        break;
    }
    case TX_GUARD:
        bits(io,CTL0,TX_ON,TX_RESET);wait_phase(TX_FIFO_RELEASE,now,1);break;
    case TX_FIFO_RELEASE:
        bits(io,CTL0,TX_RESET,TX_ON|RX_ON);wait_phase(TX_SEND,now,0);break;
    case TX_SEND:
        if(reached(now,d.deadline)){down(io,now,present_state(),0);break;}
        while(d.tx_done<d.tx_n){
            unsigned used=(rd(io,COUNT)>>8)&0x7fu;
            if(used>=FIFO || (d.guard&&d.guard!=255&&used))break;
            wr(io,TX,d.tx_buf[d.tx_done++]);
            if(d.guard&&d.guard!=255){d.due=now+guard_ms();return;}
        }
        if(d.tx_done==d.tx_n)wait_phase(TX_EMPTY,now,0);
        break;
    case TX_EMPTY:
        if(!((rd(io,COUNT)>>8)&0x7fu)){
            d.deadline=now+BYTE_LIMIT;wait_phase(REPLY,now,0);
        }else if(reached(now,d.deadline))down(io,now,present_state(),0);
        break;
    case REPLY:
        for(unsigned budget=16;budget--&&d.phase==REPLY&&(rd(io,COUNT)&0x7fu);)
            reply_byte(io,now,rd(io,RX)&255u);
        if(d.phase==REPLY&&reached(now,d.deadline))down(io,now,present_state(),0);
        break;
    case DOWN_RESET:
        bits(io,CTL1,CLOCK,0);wait_phase(DOWN_CLOCK,now,1);break;
    case DOWN_CLOCK:
        bits(io,CTL0,RX_ON|TX_ON|ACTIVE,IO_OFF);wait_phase(DOWN_IO,now,1);break;
    case DOWN_IO:
        if(!adi_bits(io,LDO_PD,1u,1u)){
            if(++d.cleanup_tries<3)d.due=now+2;
            else {d.cleanup_failed=1;finish(now);}
            break;
        }
        d.out.flags|=SIM_POWER_OFF;wait_phase(DOWN_WAIT,now,20);break;
    case DOWN_WAIT:
        if(d.retry){d.retry=0;wait_phase(LINE_INIT,now,0);break;}
        if(d.voltage_saved&&!adi_bits(io,LDO_V,0xffu,d.saved_voltage))
            d.cleanup_failed=1;
        release_gates(io);finish(now);break;
    default:down(io,now,SIM_IO_ERROR,0);break;
    }
}
void sim_engine_begin(const struct sim_io *io,uint32_t now)
{
    (void)io;
    if(d.phase!=IDLE || d.cleanup_failed)return;
    memset(&d,0,sizeof d);d.out.version=SIM_STATUS_VERSION;d.out.slot=1;
    d.out.state=SIM_PROBING;d.start=now;d.due=now;d.phase=ACQUIRE;
}
void sim_engine_read(struct pios_sim_status *out){*out=d.out;}
void sim_engine_unsupported(void)
{
    if(d.phase!=IDLE)return;
    memset(&d.out,0,sizeof d.out);
    d.out.version=SIM_STATUS_VERSION;d.out.slot=1;d.out.state=SIM_UNSUPPORTED;
}
