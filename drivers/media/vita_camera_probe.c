#include "vita_camera_probe.h"
#include "vita_camera_capture.h"
#include <string.h>

/* VITA stock board, not an assumed SC6531 reference design. See
 * Documentation/camera-probe.md. Fixed two-sensor ID reads only. */
#define APB 0x8b0000a8u
#define APB_GATES 0x80800088u /* stock I2C0 0x80000008 + GPIO D 0x00800080 */
#define MCLK 0x8d200038u
#define CLK_EN 0x8b000040u
#define GPIO 0x8a000180u
#define PD (1u<<4) /* GPIO52 */
#define I2C 0x86000000u
#define CTRL (I2C+0u)
#define CMD (I2C+4u)
#define DIV0 (I2C+8u)
#define DIV1 (I2C+12u)
#define RESET (I2C+16u)
#define BUF (I2C+24u)
#define START 0x20u
#define STOP 0x10u
#define READ 8u
#define WRITE 4u
#define NACK 2u
#define ACK 1u
#define BUSY 0x80u
#define NOT_ACK 0x40u
#define CTRL_MASK 0x7c98u
#define BUF_CONFIG 7u /* endian, execute, enable; not state/pointers */
static const uint32_t rails[]={0x82001438u,0x8200143cu,0x82001484u,0x82001488u};
/* These pad values come from the verified stock pin table and are
 * deliberately never rewritten. In particular, CCIRRST is absent there. */
static const struct {uint32_t addr,value;} pins[]={
    {0x8c000124u,0x2008u},{0x8c000130u,0x2074u},
    {0x8c000134u,0x2000u},{0x8c000138u,0x2014u}
};
#define RD(a) p->io->read(p->io->ctx,(a))
#define WR(a,v) p->io->write(p->io->ctx,(a),(v))
#define DELAY(ms) p->io->delay(p->io->ctx,(ms))
static int change(struct camera_board_session *p,uint32_t a,uint32_t mask,uint32_t v)
{
    WR(a,(RD(a)&~mask)|(v&mask));
    return (RD(a)&mask)==(v&mask)?0:-1;
}
static int analog(struct camera_board_session *p,unsigned i,uint32_t mask,uint32_t v)
{
    uint32_t old,actual;
    if(p->io->adi_read(p->io->ctx,rails[i],&old) ||
       p->io->adi_write(p->io->ctx,rails[i],(old&~mask)|(v&mask)) ||
       p->io->adi_read(p->io->ctx,rails[i],&actual))return -1;
    return (actual&mask)==(v&mask)?0:-1;
}
static int pd(struct camera_board_session *p,int high)
{
    return change(p,GPIO,PD,high?PD:0);
}
static int off(struct camera_board_session *p)
{
    int rc=0;
    if(p->gpio_saved && pd(p,1))rc=-1;
    if(change(p,CLK_EN,1u<<12,0))rc=-1;
    if(p->rails_saved){
        if(analog(p,0,1,1))rc=-1;
        if(analog(p,2,1,1))rc=-1;
    }
    DELAY(20);
    return rc;
}
static int on(struct camera_board_session *p,int sensor)
{
    /* Stock callbacks call the absent reset logical ID 0x17, and PD
       GPIO52 only. Both descriptors request 2800 mV on CAMA and CAMD. */
    if(pd(p,1))return -1;
    if(sensor==SP0821)DELAY(10);
    if(analog(p,1,255,0xa0)||analog(p,0,1,0)||
       analog(p,3,255,0xa0)||analog(p,2,1,0))return -1;
    if(sensor==SP0821)DELAY(10);
    if(change(p,MCLK,0x707u,2u|((sensor==SP0821?1u:3u)<<8))||
       change(p,CLK_EN,1u<<12,1u<<12))return -1;
    if(sensor==SP0821){
        DELAY(30);
        if(pd(p,0))return -1;
        DELAY(50);
    }else{
        DELAY(100);
        if(pd(p,0))return -1;
        DELAY(20);
        if(pd(p,1))return -1;
        DELAY(20);
        if(pd(p,0))return -1;
    }
    return 0;
}
static int wait_bits(struct camera_board_session *p,uint32_t a,uint32_t mask,uint32_t want)
{
    /* Bounded even if the hardware timer fails: no endless I2C wait.
       One millisecond between the five checks is conservative at 100k. */
    for(unsigned i=0;i<5;i++){
        if((RD(a)&mask)==want)return 0;
        DELAY(1);
    }
    return -2;
}
static int cmd(struct camera_board_session *p,unsigned flags,uint8_t val,uint8_t *out)
{
    if(wait_bits(p,CMD,BUSY,0))return -2;
    WR(CMD,((uint32_t)val<<8)|flags);
    if(wait_bits(p,CTRL,1,1)||wait_bits(p,CMD,BUSY,0))return -2;
    uint32_t x=RD(CMD);
    WR(CMD,x|ACK);
    if(out)*out=(uint8_t)(x>>8);
    return (flags&WRITE)&&(x&NOT_ACK)?-3:0;
}
static void init_bus(struct camera_board_session *p)
{
    WR(RESET,1);
    WR(BUF,RD(BUF)&4u);
    WR(CTRL,0x1000u);
    WR(CTRL,0x1800u);
    WR(DIV0,0x004a0032u);
    WR(DIV1,0);
    WR(CTRL,0x1810u); /* stock 0x1818 with CPU IRQ disabled */
    WR(CMD,ACK);
}
static int reg_read_once(struct camera_board_session *p,uint8_t addr,uint8_t reg,uint8_t *out)
{
    if(!((addr==0x43 && reg==2)||(addr==0x40 && (reg==0xf0||reg==0xf1))))return -1;
    init_bus(p);
    int rc=cmd(p,START,0,0);
    if(!rc)rc=cmd(p,WRITE,(uint8_t)(addr<<1),0);
    if(!rc)rc=cmd(p,WRITE,reg,0);
    int stop=cmd(p,STOP,0,0);
    if(!rc)rc=stop;
    if(!rc)rc=cmd(p,START,0,0);
    if(!rc)rc=cmd(p,WRITE,(uint8_t)((addr<<1)|1),0);
    if(!rc)rc=cmd(p,READ|NACK,0,out);
    stop=cmd(p,STOP,0,0);
    if(!rc)rc=stop;
    if(!rc){
        ++p->report->reads;
        p->report->last_reg=reg;
        p->report->last_value=*out;
    }
    return rc;
}
static int reg_read(void *ctx,uint8_t addr,uint8_t reg,uint8_t *out)
{
    int rc=-2;
    /* Bounded transport retries for the synchronous diagnostic. The
       resident scheduler invokes one transaction per pass instead. */
    for(unsigned i=0;i<4;i++)
        if(!(rc=reg_read_once(ctx,addr,reg,out)))break;
    return rc;
}
static int gc_write_once(struct camera_board_session *p,uint8_t reg,uint8_t value)
{
    init_bus(p);
    int rc=cmd(p,START,0,0);
    if(!rc)rc=cmd(p,WRITE,0x80,0);
    if(!rc)rc=cmd(p,WRITE,reg,0);
    if(!rc)rc=cmd(p,WRITE,value,0);
    int stop=cmd(p,STOP,0,0);
    return rc?rc:stop;
}
/* Values come only from the paired factory-read profile, never CLI input. */
static int gc_mode(struct camera_board_session *p,const struct camera_capture_config *cfg,struct camera_capture_result *cap)
{
    cap->stage=10;
    if(!cfg->pairs||cfg->count!=GC6153_PAIRS)return -10;
    if(change(p,MCLK,0x707u,0x102u))return -11; /* mode 0 requests 24 MHz */
    DELAY(20);
    cap->stage=11;
    for(unsigned i=0;i<cfg->count;i++){
        int rc=-2;
        for(unsigned retry=0;retry<4;retry++){
            rc=gc_write_once(p,cfg->pairs[i][0],cfg->pairs[i][1]);
            if(!rc)break;
        }
        if(rc)return -12;
        ++cap->writes;
    }
    DELAY(100);
    int rc=vita_camera_frame(p->io,cfg,cap);
    cap->attempts=1;
    if(!rc && cap->ymax-cap->ymin<8u){
        /* A nearly uniform first image may be a dark target or unsettled
           exposure. One further frame while the sensor remains powered,
           after a measured-frame-cadence based 500ms settle. */
        struct camera_capture_result next={0};
        DELAY(500);
        rc=vita_camera_frame(p->io,cfg,&next);
        next.writes=cap->writes; next.attempts=2;
        next.first_ymin=cap->ymin;next.first_ymax=cap->ymax;
        next.first_uvmin=cap->uvmin;next.first_uvmax=cap->uvmax;
        *cap=next;
    }
    return rc;
}
static int restore(struct camera_board_session *p,struct camera_probe_result *r)
{
    unsigned bad=0;
    if(p->rails_saved){
        int shut=off(p);
        if(shut)bad|=1u;
        /* Never restore an active supply's voltage: both were OFF before
           the probe. Restore the voltage selectors after power removal. */
        if(!shut){
            if(analog(p,1,255,p->rail[1]))bad|=2u;
            if(analog(p,3,255,p->rail[3]))bad|=4u;
        }
        for(unsigned i=0;i<4;i++)
            if(p->io->adi_read(p->io->ctx,rails[i],&r->final_rails[i]))bad|=8u;
        if(!(r->final_rails[0]&1u)||!(r->final_rails[2]&1u))bad|=8u;
    }
    if(p->gpio_saved){
        for(unsigned i=0;i<4;i++)r->gpio_before[i]=p->gpio[i];
        /* On an initially input pad GPIODATA reports the external level,
           not the output latch. Restore input direction first and write
           the saved level as the latch; don't demand the external level
           match when the camera is powered down. */
        if(p->gpio[2]&PD){
            if(pd(p,!!(p->gpio[0]&PD)))bad|=16u;
            if(change(p,GPIO+8,PD,PD))bad|=32u;
        }else{
            if(change(p,GPIO+8,PD,0))bad|=32u;
            WR(GPIO,(RD(GPIO)&~PD)|(p->gpio[0]&PD));
        }
        if(change(p,GPIO+0x18,PD,p->gpio[3]))bad|=64u;
        r->gpio_after[0]=RD(GPIO);
        if(change(p,GPIO+4,PD,p->gpio[1]))bad|=128u;
        r->gpio_after[1]=RD(GPIO+4);r->gpio_after[2]=RD(GPIO+8);
        r->gpio_after[3]=RD(GPIO+0x18);
    }
    if(p->rails_saved){
        if(change(p,MCLK,0x707u,p->clock))bad|=256u;
        if(change(p,CLK_EN,1u<<12,p->en))bad|=512u;
    }
    r->final_clock=RD(MCLK);r->final_enable=RD(CLK_EN);
    if(p->bus_saved){
        r->bus_before[0]=p->ctrl;r->bus_before[1]=p->div0;
        r->bus_before[2]=p->div1;r->bus_before[3]=p->buf;
        /* A timed-out issued command may retain BUSY after disable.
           The stock reset flushes the owned controller's command buffer.
           Initial ownership required no active command or buffer. */
        unsigned busy=(RD(CTRL)&4u)||(RD(CMD)&BUSY);
        WR(CTRL,0);
        if(busy)WR(RESET,1);
        WR(DIV0,p->div0);WR(DIV1,p->div1);WR(BUF,p->buf&BUF_CONFIG);
        WR(CTRL,p->ctrl&CTRL_MASK);
        r->bus_after[0]=RD(CTRL);r->bus_after[1]=RD(DIV0);
        r->bus_after[2]=RD(DIV1);r->bus_after[3]=RD(BUF);
        if(r->bus_after[1]!=p->div0||r->bus_after[2]!=p->div1||
           ((r->bus_after[3]^p->buf)&BUF_CONFIG))
            bad|=1024u;
        if((r->bus_after[0]&CTRL_MASK)!=(p->ctrl&CTRL_MASK) ||
           (r->bus_after[0]&4u) || (RD(CMD)&BUSY))bad|=2048u;
    }
    WR(APB+0x2000,APB_GATES&~p->gate);
    r->final_apb=RD(APB);
    if((r->final_apb&APB_GATES)!=(p->gate&APB_GATES))bad|=4096u;
    r->restore_bits=bad;
    return bad?-1:0;
}
static int acquire(struct camera_board_session *p,const struct camera_io *io,struct camera_probe_result *r)
{
    if(!p||!io||!r||!io->read||!io->write||!io->adi_read||!io->adi_write||!io->delay)return -1;
    memset(p,0,sizeof *p);p->io=io;p->all=r;
    memset(r,0,sizeof *r);
    r->candidate[0].result=r->candidate[1].result=-99;
    r->stage=1;
    int bad=io->adi_read(io->ctx,0x8200148cu,&r->sf)!=0 || r->sf==0xffffu;
    for(unsigned i=0;i<sizeof pins/sizeof *pins;i++){
        r->pads[i]=RD(pins[i].addr);
        /* SDK pin_init applies this board SF LDO-dependent bit to
           pads in 0x8c000114..12c, including MCLK. Never rewrite it. */
        uint32_t want=pins[i].value;
        if(i==0 && (r->sf&(1u<<9)))want|=0x200000u;
        if(r->pads[i]!=want)bad=1;
    }
    if(bad)return -4;
    r->stage=2;
    p->gate=r->apb=RD(APB);p->clock=r->clock=RD(MCLK);p->en=r->enable=RD(CLK_EN);
    /* Reject an already running camera. Don't commandeer a live bus or
       change a rail voltage while a different owner is using it. */
    if(p->en&(1u<<12))return -4;
    r->stage=3;
    for(unsigned i=0;i<4;i++){
        if(io->adi_read(io->ctx,rails[i],&p->rail[i])||p->rail[i]==0xffffu)return -4;
        r->initial_rails[i]=p->rail[i];
    }
    if(!(p->rail[0]&1u)||!(p->rail[2]&1u))return -4;
    r->stage=4;
    WR(APB+0x1000,APB_GATES&~p->gate);
    DELAY(1);
    if((RD(APB)&APB_GATES)!=APB_GATES)goto failed;
    r->stage=5;
    p->ctrl=RD(CTRL);r->initial_ctrl=p->ctrl;
    if((p->ctrl>>16)!=0x0700u||(p->ctrl&0x14u)||(RD(CMD)&BUSY))goto failed;
    p->div0=RD(DIV0);p->div1=RD(DIV1);p->buf=RD(BUF);
    if(p->buf&3u)goto failed;
    p->bus_saved=1;
    r->stage=6;
    p->gpio[1]=RD(GPIO+4);p->gpio[2]=RD(GPIO+8);p->gpio[3]=RD(GPIO+0x18);
    if(change(p,GPIO+4,PD,PD)){
        if(change(p,GPIO+4,PD,p->gpio[1]))r->restore=-1;
        goto failed;
    }
    p->gpio[0]=RD(GPIO);r->gpio52=!!(p->gpio[0]&PD);p->gpio_saved=1;
    if(pd(p,1)||change(p,GPIO+8,PD,PD)||change(p,GPIO+0x18,PD,0))goto failed;
    p->rails_saved=1;
    p->active=1;
    return 0;
failed:
    if(restore(p,r))r->restore=-1;
    return r->restore?-5:-4;
}
static int run(const struct camera_io *io,struct camera_probe_result *r,
               const struct camera_capture_config *cfg,struct camera_capture_result *cap)
{
    struct camera_board_session state,*p=&state;
    int rc=acquire(p,io,r);
    if(rc)return rc;
    rc=-4;
    for(unsigned i=cfg?GC6153:0;i<2;i++){
        r->stage=7+i*2;
        if(on(p,(int)i))goto done;
        p->report=&r->candidate[i];
        p->report->result=vita_sensor_match((enum vita_sensor)i,reg_read,p);
        r->stage=8+i*2;
        if(p->report->result==1){
            r->matched=(int)i+1;
            if(cfg){cap->result=gc_mode(p,cfg,cap);break;}
        }
        if(off(p))goto done;
        if(r->matched)break;
        DELAY(100);
    }
    rc=cfg?(r->matched?cap->result:-13):0;r->stage=0;
done:
    if(restore(p,r))r->restore=-1;
    return r->restore?-5:rc;
}

int vita_camera_probe(const struct camera_io *io,struct camera_probe_result *r)
{
    return run(io,r,0,0);
}
int vita_camera_capture(const struct camera_io *io,struct camera_probe_result *r,
                        const struct camera_capture_config *cfg,struct camera_capture_result *cap)
{
    if(!cfg||!cap)return -1;
    memset(cap,0,sizeof *cap);cap->result=-99;
    return run(io,r,cfg,cap);
}

int vita_camera_board_stop(struct camera_board_session *p)
{
    if(!p||!p->active)return 0;
    p->active=0;
    if(restore(p,p->all)){p->all->restore=-1;return -5;}
    return 0;
}
static int board_fail(struct camera_board_session *p,int rc)
{
    return vita_camera_board_stop(p)?-5:rc;
}
int vita_camera_board_begin(struct camera_board_session *p,const struct camera_io *io,struct camera_probe_result *r,const uint8_t (*pairs)[2],unsigned count,uint32_t now)
{
    if(!p||p->active||!pairs||count!=GC6153_PAIRS)return -10;
    int rc=acquire(p,io,r);
    if(rc)return rc;
    p->pairs=pairs;p->report=&r->candidate[GC6153];r->stage=9;
    /* GC6153 power sequence as in on(), without delaying scheduler. */
    if(pd(p,1)||analog(p,1,255,0xa0)||analog(p,0,1,0)||
       analog(p,3,255,0xa0)||analog(p,2,1,0)||
       change(p,MCLK,0x707u,0x302u)||change(p,CLK_EN,1u<<12,1u<<12))
        return board_fail(p,-11);
    p->phase=1;p->deadline=now+100u;
    return 1;
}
int vita_camera_board_poll(struct camera_board_session *p,uint32_t now)
{
    if(!p||!p->active)return -1;
    if((int32_t)(now-p->deadline)<0)return 1;
    switch(p->phase){
    case 1: if(pd(p,0))return board_fail(p,-11);p->phase=2;p->deadline=now+20u;return 1;
    case 2: if(pd(p,1))return board_fail(p,-11);p->phase=3;p->deadline=now+20u;return 1;
    case 3: if(pd(p,0))return board_fail(p,-11);p->phase=4;return 1;
    case 4:{
        uint8_t value=0;
        if(reg_read_once(p,0x40,(uint8_t)(0xf0u+p->index),&value)||value!=(p->index?0x53u:0x61u)){
            if(++p->retries>=4){p->report->result=-13;return board_fail(p,-13);}
            return 1;
        }
        p->retries=0;
        if(++p->index<2)return 1;
        p->report->result=1;p->all->matched=2;
        if(change(p,MCLK,0x707u,0x102u))return board_fail(p,-11);
        p->index=0;p->phase=5;p->deadline=now+20u;return 1;
    }
    case 5:
        /* Exactly one bounded transaction per pass. A failing write does
           not advance the private mode sequence. */
        if(gc_write_once(p,p->pairs[p->index][0],p->pairs[p->index][1])){
            if(++p->retries>=4)return board_fail(p,-12);
            return 1;
        }
        p->retries=0;
        if(++p->index<GC6153_PAIRS)return 1;
        p->phase=6;p->deadline=now+100u;return 1;
    case 6: p->all->stage=0;return 0;
    default: return board_fail(p,-11);
    }
}
