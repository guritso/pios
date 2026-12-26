/* Capture-only private hardware path, included after sc6531e.h in the
 * same translation unit. Shared board identity, PMU prerequisite,
 * calibration and masked ownership/rollback are exactly the local
 * speaker driver's. Never enable any analog speaker/headphone route.
 *
 * Sources: stock Vita backup routine 0x43850 (ADC), 0x43a06 (ADC power),
 * 0x43a18 (reset pulse), 0x43a3a (PGA), 0x43aae (bias); matching
 * same-chip real microphone implementation: LoS-OS audio/mic.rs and
 * audio/fm.rs::record. See Documentation/microphone.md.
 */
#include "mic_hw_api.h"

#define MIC_B 0x82001380u
#define MIC_A 0x82001280u
#define MIC_DMA_BASE (DMAC+0x1100u) /* one-based channel 5 */
#define MIC_DMA_REQ (DMAC+0x2020u)  /* ADC0 request 9 */
#define MIC_DMA_ID 5u
#define MIC_VB_DMA (1u<<11)
#define MIC_AMP_A 0x0580u
/* Excluding microphone bias (bit1), all physical PA/mixer switches. */
#define MIC_OUT_MIX 0x0ba5u
#define MIC_DRIVERS 0x3823u
#define MIC_DAC_POWER 0x0180u
#define MIC_BIAS 2u
static int16_t mic_dma_samples[MIC_BLOCK] __attribute__((aligned(32)));
static unsigned mic_phase, mic_vbc, mic_channel, mic_gate, mic_bad, mic_transaction;
static unsigned mic_lane_hw,mic_rate_hw, mic_gain_hw, mic_dma_previous_ms, mic_dma_armed_ms, mic_dma_fast;
static uint32_t mic_due, mic_deadline;
static uint32_t mic_dma_route, mic_dma_saved[6];
enum { M_OFF, M_RESET, M_CAL_PREP, M_CAL_WAIT, M_BIAS_WAIT, M_CAPTURE };

int mic_hw_available(void)
{
    if(!supported_board())return -ENODEV_;
    if(audio_pmu_boot.state!=2 || restore_failed || mic_bad)return -EIO_;
    return 0;
}
int mic_hw_faulted(void){return mic_bad || restore_failed;}

static int mic_route_matches(int bias, int powered)
{
    uint32_t out,mix,power,amps,dig;
    return read_reg(MIC_B+0x1c,&out) && read_reg(MIC_B+0x20,&mix) &&
           read_reg(MIC_B+0x10,&power) && read_reg(MIC_B,&amps) &&
           read_reg(MIC_A+0x30,&dig) &&
           (out&MIC_DRIVERS)==(powered?0x1800u:0u) &&
           !(mix&MIC_OUT_MIX) && (!powered || (mix&0x1000u)) &&
           (power&MIC_DAC_POWER)==(powered?MIC_DAC_POWER:0u) &&
           (amps&MIC_AMP_A)==(powered?MIC_AMP_A:0u) &&
           (dig&0x14u)==(powered?0x14u:0u) &&
           (READ32(DAC)&5u)==(powered?5u:0u) &&
           (!!(mix&MIC_BIAS)==!!bias);
}
static void mic_gate_drop(void)
{
    if(mic_gate && !mic_bad && READ32(DMAC+0x18)==0)
        WRITE32(DMAGATE+0x2000,1);
    mic_gate=0;
}
static int mic_dma_acquire(void)
{
    uintptr_t p=(uintptr_t)mic_dma_samples;
    if(mic_channel||mic_bad||p<0x14000000u||p+sizeof mic_dma_samples>0x14374000u||(p&31u))
        return -EIO_;
    if(!(READ32(DMAGATE)&1u)) {
        WRITE32(DMAGATE+0x1000,1);
        if(!(READ32(DMAGATE)&1u))return -EIO_;
        mic_gate=1;
    }
    for(unsigned i=0;i<64;++i){
        uint32_t a=DMAC+0x2000u+4*i;
        if(a!=MIC_DMA_REQ && (READ32(a)&0x3fu)==MIC_DMA_ID)goto busy;
    }
    mic_dma_route=READ32(MIC_DMA_REQ);
    if((mic_dma_route && mic_dma_route!=MIC_DMA_ID) ||
       (READ32(MIC_DMA_BASE)&0x10001u) ||
       (READ32(MIC_DMA_BASE+8)&1u) ||
       (READ32(MIC_DMA_BASE+12)&0x1f1fu) ||
       (READ32(DMAC+0x18)&(1u<<(MIC_DMA_ID-1))))goto busy;
    for(unsigned i=0;i<6;++i)mic_dma_saved[i]=READ32(MIC_DMA_BASE+doff[i]);
    mic_channel=1;
    WRITE32(MIC_DMA_REQ,MIC_DMA_ID);
    return READ32(MIC_DMA_REQ)==MIC_DMA_ID?0:-EIO_;
busy:
    mic_gate_drop();
    return -EBUSY_;
}
static int mic_dma_stop(void)
{
    if(!mic_channel)return 1;
    if(READ32(MIC_DMA_BASE+8)&1u){
        WRITE32(MIC_DMA_BASE,1);
        unsigned n=256;
        while(n && !(READ32(MIC_DMA_BASE)&(1u<<16)) &&
                   (READ32(MIC_DMA_BASE+8)&1u))--n;
        if(!n)return 0;
        WRITE32(MIC_DMA_BASE+8,READ32(MIC_DMA_BASE+8)&~1u);
        WRITE32(MIC_DMA_BASE,0);
    }
    if(READ32(MIC_DMA_BASE+8)&1u)return 0;
    WRITE32(MIC_DMA_BASE+12,DMA_W1C);
    return 1;
}
static int mic_dma_release(void)
{
    if(!mic_channel){mic_gate_drop();return 1;}
    if(!mic_dma_stop()){
        mic_bad=1; /* destination remains allocated, inaccessible forever */
        klog("mic","DMA","stop timeout; channel quarantined");
        return 0;
    }
    WRITE32(MIC_DMA_REQ,mic_dma_route);
    for(unsigned k=2;k<6;++k)WRITE32(MIC_DMA_BASE+doff[k],mic_dma_saved[k]);
    WRITE32(MIC_DMA_BASE+12,mic_dma_saved[1]&0x13u);
    WRITE32(MIC_DMA_BASE+8,mic_dma_saved[0]&~1u);
    int ok=READ32(MIC_DMA_REQ)==mic_dma_route && !(READ32(MIC_DMA_BASE+8)&1u);
    for(unsigned k=2;k<6;++k)if(READ32(MIC_DMA_BASE+doff[k])!=mic_dma_saved[k])ok=0;
    mic_channel=0;
    if(!ok)mic_bad=1;
    /* Discard all retained microphone data, only after DMA is stopped. */
    clean_invalidate_dcache_range(mic_dma_samples,mic_dma_samples+MIC_BLOCK);
    memset(mic_dma_samples,0,sizeof mic_dma_samples);
    clean_invalidate_dcache_range(mic_dma_samples,mic_dma_samples+MIC_BLOCK);
    mic_gate_drop();
    return ok;
}
static int mic_dma_arm(uint32_t now)
{
    if(!mic_channel||mic_bad||READ32(MIC_DMA_BASE+8)&1u)return 0;
    clean_invalidate_dcache_range(mic_dma_samples,mic_dma_samples+MIC_BLOCK);
    WRITE32(MIC_DMA_BASE+8,0x30000u);
    WRITE32(MIC_DMA_BASE+12,DMA_W1C);
    WRITE32(MIC_DMA_BASE+16,VBC+8u); /* only physical ADC0 FIFO */
    WRITE32(MIC_DMA_BASE+20,(uint32_t)(uintptr_t)mic_dma_samples);
    WRITE32(MIC_DMA_BASE+24,0x50100000u|sizeof mic_dma_samples);
    WRITE32(MIC_DMA_BASE+28,sizeof mic_dma_samples);
    if(READ32(MIC_DMA_BASE+16)!=VBC+8u ||
       READ32(MIC_DMA_BASE+20)!=(uintptr_t)mic_dma_samples ||
       READ32(MIC_DMA_BASE+24)!=(0x50100000u|sizeof mic_dma_samples) ||
       READ32(MIC_DMA_BASE+28)!=sizeof mic_dma_samples)return 0;
    WRITE32(MIC_DMA_BASE+8,0x20001u);
    mic_dma_armed_ms=now;
    return 1;
}
int mic_hw_stop(void)
{
    if(!mic_transaction)return !mic_bad;
    int ok=1;
    if(mic_vbc){
        /* Stop delivery to memory first, even on a failed analog ADI
           transaction. Disable ADC enable path before releasing buffers. */
        WRITE32(VBC+0x18,READ32(VBC+0x18)&~(VB_ON|MIC_VB_DMA));
        WRITE32(DAC,READ32(DAC)&~0xfu);
        if((READ32(VBC+0x18)&(VB_ON|MIC_VB_DMA)) || (READ32(DAC)&0xfu))
            ok=0;
        WRITE32(VBC+0x1c8,1);
        /* Turn off physical mic bias and ADC routes explicitly if
           capture setup reached them. The saved idle fields were zero. */
        uint32_t v;
        if(!read_reg(MIC_B+0x20,&v)||
           ((v&MIC_BIAS)&&!write_reg(MIC_B+0x20,v&~MIC_BIAS)))ok=0;
        if(!read_reg(MIC_A+0x30,&v)||
           ((v&0x3cu)&&!write_reg(MIC_A+0x30,v&~0x3cu)))ok=0;
    }
    if(!mic_dma_release())ok=0;
    /* Shared cal/snapshot restoration, same proven local codec path.
       No playback DMA is owned, and vbc_owned remains false. */
    if(mic_phase!=M_OFF || mic_vbc || nchanges || cal_active)hw_stop();
    if(restore_failed)ok=0;
    if(mic_vbc){
        uint32_t v;
        if(!read_reg(MIC_B+0x20,&v)||(v&MIC_BIAS)||
           !read_reg(MIC_A+0x30,&v)||(v&0x28u))ok=0;
    }
    mic_transaction=mic_vbc=0;mic_phase=M_OFF;
    if(!ok){
        mic_bad=1;
        klog("mic","restore","capture disabled; codec quarantined");
    }
    return ok;
}
int mic_hw_start(unsigned rate,unsigned gain,unsigned lane)
{
    int rc=mic_hw_available();
    if(rc<0)return rc;
    if(local_pcm_busy()||mic_phase!=M_OFF||mic_channel||mic_vbc||nchanges||cal_active||vbc_owned)
        return -EBUSY_;
    if(lane>1)return -EINVAL_;
    mic_lane_hw=lane;mic_rate_hw=rate;mic_gain_hw=gain;mic_transaction=1;
    /* Keep ADC gates low through reset and common calibration. The
       LoS-OS connect sequence raises both only after codec setup. */
    if(!setbits(CLK+0xb8,3,2)||!setbits(CLK+0xbc,7,2)||
       !setbits(APB+0x2d8,1u<<18,1u<<18)||
       !setbits(APB+0x1c4,0x77cu,0x764u)||
       !setbits(APB+0xa8,1u<<28,1u<<28)||
       !setbits(0x8200140c,0x83u,0x83u))goto io_error;
    if((READ32(VBC+0x18)&0xfe00u)||(READ32(DAC)&0xfu)){
        mic_hw_stop();return -EBUSY_;
    }
    /* No borrowed analog output path: reject active PA, mixers or bias.
       Check the powered recording profile separately before bias. */
    uint32_t out,mix,power,dig;
    if(!read_reg(MIC_B+0x1c,&out)||!read_reg(MIC_B+0x20,&mix)||
       !read_reg(MIC_B+0x10,&power)||!read_reg(MIC_A+0x30,&dig))goto io_error;
    if((out&MIC_DRIVERS)||(mix&(MIC_OUT_MIX|MIC_BIAS))||
       (power&MIC_DAC_POWER)||(dig&0x3cu)){
        mic_hw_stop();return -EBUSY_;
    }
    rc=mic_dma_acquire();
    if(rc<0){mic_hw_stop();return rc;}
    mic_vbc=1;
    if(!setbits(VBC+0x18,0xffffu,0)||
       !setbits(VBC+0x10,0xffffu,0x9f9fu)||
       !setbits(VBC+0x14,0xefffu,0)||
       !setbits(VBC+0x3c,0x153u,0)||
       !setbits(VBC+0x40,0xffu,0)||
       !setbits(VBC+0x80,0x3fu,lane)||
       !setbits(VBC+0x84,0xffffu,0x1818u)||
       !setbits(VBC+0x1c4,3,0))goto io_error;
    clear_banks(); /* DAC banks stay silent throughout capture. */
    WRITE32(VBC+0x1c8,3);
    WRITE32(APB+0x1068,1u<<21);
    if(!setbits(0x82001414,0x40,0x40)){
        WRITE32(APB+0x2068,1u<<21);goto io_error;
    }
    WRITE32(APB+0x2068,1u<<21);
    if(!setbits(0x82001414,0x40,0))goto io_error;
    mic_phase=M_RESET;mic_due=HW_TIME()+5u;
    return 0;
io_error:
    mic_hw_stop();return -EIO_;
}
int mic_hw_gain(unsigned gain)
{
    mic_gain_hw=gain;
    if(mic_phase!=M_CAPTURE)return 0;
    uint32_t v;
    if(!setbits(MIC_B+0x18,0x1c0u,gain<<6)||
       !read_reg(MIC_B+0x18,&v)||(v&0x1c0u)!=(gain<<6))return -EIO_;
    return 0;
}
static int mic_connect(void)
{
    /* VITA recording snapshot 20261226-120604: both codec halves
       powered, speaker switches off. DAC banks contain silence and
       only ADC0 DMA is armed. Verify the route before applying bias. */
    uint32_t v;
    if(!setbits(MIC_B,MIC_AMP_A,0)||!mic_route_matches(0,0)||
       !setbits(APB+0x1c4,0x18u,0x18u)||
       !setbits(DAC+0xc,0xffffu,0x81aau)||
       !setbits(DAC+0x10,0xffffu,0x100u)||
       !setbits(DAC+0x14,0xffffu,8u)||
       !setbits(DAC+0x38,0xffffu,0x9999u)||
       !setbits(DAC+0x3c,0xffu,1u)||
       !setbits(MIC_B+0x24,0x3fffu,0x2f00u)||
       !setbits(MIC_B+0x20,0x1000u,0x1000u)||
       !setbits(MIC_B+0x1c,0x1800u,0x1800u)||
       !setbits(MIC_B+0x10,MIC_DAC_POWER,MIC_DAC_POWER)||
       !setbits(MIC_B,MIC_AMP_A,MIC_AMP_A)||
       !setbits(MIC_A+0x30,0x3cu,0x3cu)||
       !setbits(MIC_B+0x10,0x400u,0x400u)||
       !setbits(MIC_B+0x14,0x8000u,0x8000u)||
       !setbits(MIC_B+0x14,0x4000u,0x4000u)||
       !setbits(MIC_B+0x14,0xc0u,0xc0u)||
       !setbits(MIC_B+0x14,0x800u,0x800u)||
       !setbits(MIC_B+0x14,0x400u,0x400u)||
       !setbits(MIC_B+0x14,0x400u,0)||
       /* Same low mixer fields as Normal and LoS-OS tune_analog.
          Restore on stop. */
       !setbits(MIC_B+0x18,0x1ffu,(mic_gain_hw<<6)|0x12u)||
       !setbits(DAC,0x3cfu,0xfu)||
       !mic_route_matches(0,1)||
       !setbits(MIC_B+0x20,MIC_BIAS,MIC_BIAS)||
       !mic_route_matches(1,1))return 0;
    return read_reg(MIC_A+0x30,&v)&&(v&0x3cu)==0x3cu &&
           read_reg(MIC_B+0x10,&v)&&(v&0x580u)==0x580u &&
           read_reg(MIC_B+0x14,&v)&&(v&0xccc0u)==0xc8c0u &&
           read_reg(MIC_B+0x18,&v)&&(v&0x1c0u)==(mic_gain_hw<<6) &&
           (READ32(DAC)&0x3cfu)==0xfu && (READ32(DAC+0x18)&0xfu)==mic_rate_hw/4000u &&
           (READ32(VBC+0x80)&0x3fu)==mic_lane_hw;
}
int mic_hw_poll(int16_t out[MIC_BLOCK])
{
    uint32_t now=HW_TIME(),v;
    if(mic_phase==M_OFF)return 0;
    if(mic_phase==M_CAPTURE){
        uint32_t status=READ32(MIC_DMA_BASE+12);
        if(status&DMA_RAW_ERR)return -EIO_;
        if((status&DMA_RAW_DONE)&&!(READ32(MIC_DMA_BASE+8)&1u)){
            unsigned period=MIC_BLOCK*1000u/mic_rate_hw;
            unsigned elapsed=now-mic_dma_armed_ms;
            /* A bank already full while the scheduler was delayed can
               legitimately complete immediately after rearming. Do not
               turn that single event into a false sample rate. Reject
               only sustained impossible cadence; first banks are
               discarded by the capture frontend. */
            if(elapsed+2u<period){
                if(++mic_dma_fast>3)return -EIO_;
            }else mic_dma_fast=0;
            /* DMA is finished before cache invalidation and reuse.
               Never read a region still being written by the controller. */
            clean_invalidate_dcache_range(mic_dma_samples,mic_dma_samples+MIC_BLOCK);
            memcpy(out,mic_dma_samples,sizeof mic_dma_samples);
            int late=elapsed>2u*period+2u;
            mic_dma_previous_ms=now;
            if(!mic_dma_arm(now))return -EIO_;
            /* A late completion can mean intervening hardware banks
               were overwritten. Report a discontinuity, not an invented
               exact number of samples lost. */
            return late?2:1;
        }
        return now-mic_dma_previous_ms>=250u?-ETIMEDOUT_:0;
    }
    if((int32_t)(now-mic_due)<0)return 0;
    switch(mic_phase){
    case M_RESET:
        if(!setbits(DAC+8,0xa664u,0x600u)|| /* 24-bit ADC IIS, no loop */
           !setbits(DAC+0x18,0xfu,mic_rate_hw/4000u)||
           !setbits(DAC+0x1c,1,0)||
           !setbits(0x82001408,0x10,0x10)||
           !setbits(MIC_B,0xa200u,0xa200u)||
           !setbits(MIC_B+0x10,0x380fu,0x380du)||
           !read_reg(MIC_B+0x54,&v))return -EIO_;
        /* Common factory calibration, exact table and timing as output
           driver, isolated before any capture bias or mixer enable. */
        if((v&0x1400)==0x1400){
            if(!post_cal())return -EIO_;
            mic_phase=M_BIAS_WAIT;mic_due=now+5u;return 0;
        }
        if(!setbits(MIC_B+0x2c,0x11u,1u)||!setbits(MIC_B+0x3c,1,0)||!begin_cal())
            return -EIO_;
        mic_phase=M_CAL_PREP;mic_due=now+10u;return 0;
    case M_CAL_PREP:
        if(!write_reg(MIC_B+0x54,0x6006u)||!write_reg(MIC_B+0x54,0xe006u))return -EIO_;
        mic_phase=M_CAL_WAIT;mic_due=now+10u;mic_deadline=now+120u;return 0;
    case M_CAL_WAIT:
        if(!read_reg(MIC_B+0x54,&v))return -EIO_;
        if((v&0x1400u)!=0x1400u){
            mic_due=now+2u;
            return (int32_t)(now-mic_deadline)>=0?-ETIMEDOUT_:0;
        }
        if(!restore_cal()||!post_cal())return -EIO_;
        mic_phase=M_BIAS_WAIT;mic_due=now+5u;return 0;
    case M_BIAS_WAIT:
        if(!mic_connect()||!mic_dma_arm(now)||
           !setbits(VBC+0x18,VB_ON|MIC_VB_DMA,MIC_VB_DMA)||
           !setbits(VBC+0x18,VB_ON,VB_ON))return -EIO_;
        if((READ32(VBC+0x18)&0xfe00u)!=(VB_ON|MIC_VB_DMA))return -EIO_;
        mic_dma_previous_ms=now;mic_dma_fast=0;mic_phase=M_CAPTURE;return 0;
    default:return -EIO_;
    }
}
