/* SC6531E Vita IV, stock no-headset ringtone route. Private to audio.c.
   See Documentation/audio.md for original call sites and silicon registers.
   No ADC, microphone capture, jack-detection cycle, charger or Bluetooth control. */
#include "../mtd/flash_ro.h"
#include "../mtd/nv.h"

#define VBC 0x82003000u
#define DAC 0x8a002000u
#define APB 0x8b000000u
#define CLK 0x8d200000u
#define ADI_ADDR 0x82001000u
#define VB_ON (1u << 15)
#define VB_RAM (1u << 10)
#define VB_BANK1 (1u << 9)
#define VB_DA_DMA (3u << 13)
#define DMAC 0x20100000u
#define DMAGATE 0x20500080u
#define DMA_RAW_DONE (1u<<9)
#define DMA_RAW_ERR (1u<<12)
#define DMA_W1C ((1u<<28)|(3u<<24))

#define READ32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define WRITE32(a,v) (READ32(a)=(v))
extern uint32_t sys_timer_ms(void);
#define HW_TIME() sys_timer_ms()

static int read_reg(uint32_t addr, uint32_t *v)
{
    if (addr < ADI_ADDR || addr >= ADI_ADDR + 0x600) {
        *v = READ32(addr);
        return 1;
    }
    unsigned r=addr-ADI_ADDR;
    unsigned n=0;
    while (n<256 && !(READ32(0x82000004)&(1u<<21))) ++n;
    if (n==256) return 0;
    WRITE32(0x82000008,r);
    for (n=0;n<256;++n) {
        uint32_t val=READ32(0x8200000c);
        if ((val>>16)==r) { *v=val & 0xffffu; return 1; }
    }
    return 0;
}

static int write_reg(uint32_t addr, uint32_t v)
{
    if (addr < ADI_ADDR || addr >= ADI_ADDR + 0x600) {
        WRITE32(addr,v); return 1;
    }
    unsigned n=0;
    while(n<256 && (READ32(0x82000004)&(1u<<22))) ++n;
    if(n==256) return 0;
    WRITE32(addr,v);
    for(n=0;n<256;++n) if(READ32(0x82000004)&(1u<<21)) {return 1;}
    return 0;
}

/* Only the original factory calibration from this phone's own flash may
   run. These checks are independent of application input and NV settings. */
static const uint16_t factory_cal[18] = {
    0xbb80,0x840c,0x1200,0xe060,0x3d8d,0x2400,0x0012,0,0,
    0x1444,0x0040,0x0023,0,0xffff,0,0x2cd8,0x7e6c,0x3820
};
#ifdef PIOS_NOR_V2
__attribute__((noinline,used))
#endif
static int supported_board(void)
{
    if (platform != VITA_BOARD) return 0;
    const volatile uint32_t *f=nv_map();
    if (!flash_ro_has_layout(f)) return 0;
#ifdef PIOS_NOR_V2
    extern const uint16_t vita_audio[18];
    const uint16_t *table=vita_audio;
#else
    const volatile uint16_t *table=(const volatile uint16_t *)f + 0x91330/2;
#endif
    for(unsigned i=0;i<18;++i) if(table[i]!=factory_cal[i]) return 0;
    return 1;
}

#include "boot_pmu_stock.h"

static struct { uint32_t addr, saved, mask; } changes[96];
static unsigned nchanges, cal_active, phase, requested_mute, vbc_owned, restore_failed;
extern void clean_invalidate_dcache_range(void *start, void *end);
/* Kernel-only, whole-cache-line fragments. Mono shares the first source;
   interleaved stereo needs two independent, fixed DAC DMA destinations. */
#define PERIOD_MAX (4u*BLOCK_SAMPLES)
#define DMA_IRQ (1u<<31)
#define DMA_ENABLE 0x12u /* block done and configuration error */
struct period {
    int16_t lane[2][PERIOD_MAX];
    unsigned frames, samples;
};
_Static_assert(sizeof(struct period)<=PAGE_SIZE,"period must fit a pinned page");
static struct period *periods[2];
static struct {
    unsigned owned, gate_changed, busy, faulted, cadence, armed_ms;
    unsigned active, prepared, irq_owned, error;
    unsigned saved[2][6], route[2];
} dmap;
static uint16_t before_cal[18];
static uint32_t due, deadline, last_event, prev_wrap_ms, previous_pos;
enum { OFF, RESET_WAIT, CAL_PREP, CAL_WAIT, BIAS_WAIT, PLAY };
static const char *hw_stage(void)
{
    static const char *const names[] = {"off","reset","cal-prep","cal-wait","bias","play"};
    return phase < sizeof names / sizeof *names ? names[phase] : "unknown";
}

/* Snapshot only the bits we change. Other users can change unrelated
   clock enables or pin settings while the game is alive. */
static int setbits(uint32_t a, uint32_t mask, uint32_t val)
{
    uint32_t old;
    if(!read_reg(a,&old)) return 0;
    unsigned i=0;
    for(;i<nchanges && changes[i].addr!=a;++i) {}
    if(i==nchanges) {
        if(nchanges==sizeof changes/sizeof changes[0]) return 0;
        ++nchanges;
        changes[i].addr=a; changes[i].saved=0; changes[i].mask=0;
    }
    changes[i].saved|=old & mask & ~changes[i].mask;
    changes[i].mask|=mask;
    uint32_t next=(old&~mask)|(val&mask);
    return next==old || write_reg(a,next);
}

static int restore_cal(void)
{
    int ok=1;
    if(cal_active) {
        for(unsigned i=0;i<18;++i)
            if(!write_reg(0x82001380u+4*i,before_cal[i])) ok=0;
        if(ok) cal_active=0;
    }
    return ok;
}

static int begin_cal(void)
{
    uint32_t v;
    for(unsigned i=0;i<18;++i) {
        if(!read_reg(0x82001380u+4*i,&v)) return 0;
        before_cal[i]=(uint16_t)v;
    }
    cal_active=1;
    for(unsigned i=0;i<18;++i)
        if(!write_reg(0x82001380u+4*i,factory_cal[i])) return 0;
    return write_reg(0x820013d0,0) &&
           write_reg(0x8200139c,factory_cal[7]|4u);
}

static int post_cal(void)
{
    return setbits(0x820012b8,0x1f,0x1f) &&
           setbits(0x820013ac,0x20,0x20) &&
           setbits(0x82001380,0x1000,0x1000) && setbits(0x82001380,0x800,0x800) &&
           setbits(0x82001384,0x7c0,0x100);
}

/* The handset's stock boot establishes this state well before the first
   Normal ringtone. 0x431de(1) -> 0x43b0e clears bit 6 before recording
   board initialization; 0x431fe(0) -> 0x43afc clears bit 11. The later
   calibration temporarily writes 0x40 and RESTORES the pre-cal state.
   These are observed idle masks, not a documented speaker mute/gain.
   Do not replay the jack-detection/ADC procedure or pulse 0x1394. */
#define BOARD_IDLE_REG 0x820013a8u
#define BOARD_IDLE_MASK 0x0840u
static int factory_board_idle(void)
{
    uint32_t pre, out, amps;
    if(!read_reg(BOARD_IDLE_REG,&pre)) return -EIO_;
    pathdiag.idle_pre=pre; pathdiag.idle_reads=1;
    if(pre & BOARD_IDLE_MASK) {
        /* Do not reroute a live analogue output which we do not own. */
        if(!read_reg(0x8200139c,&out) || !read_reg(0x820013a0,&amps)) return -EIO_;
        if((out&0x2001u) || (amps&0x820u)) return -EBUSY_;
        if((pre&0x40u) && !setbits(BOARD_IDLE_REG,0x40,0)) return -EIO_;
        if((pre&0x800u) && !setbits(BOARD_IDLE_REG,0x800,0)) return -EIO_;
    }
    if(!read_reg(BOARD_IDLE_REG,&pathdiag.idle_after)) return -EIO_;
    pathdiag.idle_reads|=2;
    return (pathdiag.idle_after & BOARD_IDLE_MASK) ? -EIO_ : 0;
}

static int enable_speaker(void)
{
    /* Apply the observed board's Normal profile, not zero-reset deltas.
       0x41960(8) writes both output nibbles and the PGA field even when
       a zero-initialized emulator already reads zero. On the physical
       board the old implementation actually left the two nibbles at 4.
       0x42578 then applies 15 to the *inactive* output (0x434aa),
       rather than raising the active speaker's profile gain. */
    return read_reg(0x820013a4,&pathdiag.pre_ana) &&
           read_reg(0x82001398,&pathdiag.pre_mix) &&
           setbits(0x820013a4,0x0f00,0x0f00) &&
           setbits(0x82001390,0x100,0x100) && setbits(0x82001390,0x80,0x80) &&
           setbits(0x8200140c,0x80,0x80) && setbits(0x8200140c,2,2) &&
           setbits(DAC+0x38,0xffff,0x9999) && setbits(DAC+0x3c,0xff,1) &&
           /* AUD_TOP_CTRL selects IIS0 and then enables left/right DACs.
              Never enable either ADC path. */
           setbits(DAC+0x00,0x31,1) && setbits(DAC+0x00,4,4) &&
           setbits(0x8200139c,0x1000,0x1000) && setbits(0x8200139c,0x800,0x800) &&
           setbits(0x820013a0,0x1004,0x1000) &&
           setbits(0x820012b0,4,4) && setbits(0x820012b0,0x10,0x10) &&
           setbits(0x82001398,0x38,0x10) && setbits(0x82001398,7,2) &&
           setbits(0x8200139c,0x2000,0x2000) && setbits(0x8200139c,1,1) &&
           setbits(0x820013a0,0x800,0x800) && setbits(0x820013a0,0x20,0x20);
}

static int apply_normal_profile(void)
{
    /* Stock blocks 198247424..198248656: arm the digital mute FSM before
       applying these existing Normal gains, not after them. */
    return setbits(0x820013a4,0x3000,0x2000) && setbits(0x820013a4,0x0f00,0) &&
           setbits(0x820013a4,0xf0,0) && setbits(0x82001398,0x1c0,0) &&
           setbits(0x820013a4,0x0f,0) && setbits(0x820013a4,0x0f00,0xf00);
}

static int verify_route(void)
{
    if(!read_reg(BOARD_IDLE_REG,&pathdiag.idle_play)) return 0;
    pathdiag.idle_reads|=4;
    if(pathdiag.idle_play & BOARD_IDLE_MASK) return 0;
    pathdiag.top=READ32(DAC)&0xffff;
    pathdiag.sdm1=READ32(DAC+0x14)&0x3ff;
    pathdiag.adloop=READ32(DAC+0x1c)&1;
    pathdiag.ddif=READ32(DAC+0x40)&0x7f;
    /* Independent readback of the entire factory calibration register
       table, not just the fields modified by PiOS. No extra writes. */
    for(unsigned i=0;i<18;++i) {
        uint32_t val;
        if(read_reg(0x82001380u+4*i,&val)) {
            pathdiag.analog_full[i]=(uint16_t)val;
            pathdiag.analog_valid|=1u<<i;
        }
    }
    if(read_reg(0x820013d4,&pathdiag.analog_cal_play))pathdiag.analog_cal_valid|=2;
    /* Snapshot once while the real speaker route is active, rather than
       comparing a restored register to a running factory ringtone. Only
       documented/observed masks below are requirements; other bits and
       the board's unknown silicon reset defaults are evidence, not values
       to write from a zero-initialized emulator. */
    return read_reg(0x82001380,&pathdiag.bias) && read_reg(0x82001384,&pathdiag.pga) &&
           read_reg(0x82001390,&pathdiag.common) && read_reg(0x820013ac,&pathdiag.ref) &&
           read_reg(0x820012b0,&pathdiag.aux0) && read_reg(0x820012b8,&pathdiag.aux1) &&
           read_reg(0x82001408,&pathdiag.amod) && read_reg(0x8200140c,&pathdiag.aclock) &&
           read_reg(0x82001548,&pathdiag.pmu0) && read_reg(0x8200154c,&pathdiag.pmu1) &&
           read_reg(0x820013a4,&pathdiag.ana) &&
           read_reg(0x82001398,&pathdiag.mix) &&
           read_reg(0x8200139c,&pathdiag.out) &&
           read_reg(0x820013a0,&pathdiag.ampen) &&
           (pathdiag.ana&0x3fff)==0x2f00 && (pathdiag.mix&0x1ff)==0x12 &&
           (pathdiag.out&0x3801)==0x3801u && (pathdiag.ampen&0x1824)==0x1820 &&
           (pathdiag.top&0x35)==5 && pathdiag.sdm1==8u && !pathdiag.adloop;
}

static void observe_mute(void)
{
    /* Actual DAC mute FSM: idle / mute up / done / mute down, §11.5.2.9.
       Sample at start and bank boundaries. This is not the FM SMUTE_STS. */
    pathdiag.mute_state=READ32(DAC+0x20)&3;
    pathdiag.mute_seen|=1u<<pathdiag.mute_state;
}

/* The original firmware calls 0x8247e and allocates one-based channel IDs
   3 and 4 for requests 12 and 11. Its actual register trace (0x2d62e)
   confirms which physical endpoint each one serves. No DMAC global reset,
   software requests, link-list descriptors, or RAM destinations. */
static uint32_t channel(unsigned i) { return DMAC+0x1080u+i*0x40u; }
static uint32_t request(unsigned i) { return DMAC+0x202cu-i*4u; }
static const unsigned doff[6] = {8,12,16,20,24,28};

static void maybe_drop_dma_gate(void)
{
    if(dmap.gate_changed && !dmap.faulted && READ32(DMAC+0x18)==0)
        WRITE32(DMAGATE+0x2000,1);
    dmap.gate_changed=0;
}
static int acquire_dma(void)
{
    if(dmap.faulted || dmap.owned) return -EBUSY_;
    if(!(READ32(DMAGATE)&1u)) {
        WRITE32(DMAGATE+0x1000,1);
        if(!(READ32(DMAGATE)&1u)) return -EIO_;
        dmap.gate_changed=1;
    }
    /* Exclude a foreign mapping to either target channel, even if not active
       yet. Also refuse occupied target request slots and stale interrupts. */
    for(unsigned j=0;j<64;++j) {
        uint32_t a=DMAC+0x2000+4*j, m=READ32(a)&0x3fu;
        if((m==3 && a!=request(0)) || (m==4 && a!=request(1)))
            goto busy;
    }
    for(unsigned i=0;i<2;++i) {
        uint32_t ch=channel(i);
        dmap.route[i]=READ32(request(i));
        if((dmap.route[i] && dmap.route[i]!=3+i) ||
           (READ32(ch)&0x10001) || (READ32(ch+8)&1) ||
           (READ32(ch+12)&0x1f1f) || (READ32(DMAC+0x18)&(1u<<(2+i))))
            goto busy;
        for(unsigned k=0;k<6;++k) dmap.saved[i][k]=READ32(ch+doff[k]);
    }
    for(unsigned i=0;i<2;i++){
        periods[i]=(struct period *)page_alloc_for(MEM_AUDIO);
        if(!periods[i]){
            if(i) page_free((uintptr_t)periods[0]);
            maybe_drop_dma_gate();
            return -ENOMEM_;
        }
    }
    period_frames=BLOCK_SAMPLES*(stream_rate>=44100?4u:stream_rate>=22050?2u:1u);
    dmap.active=dmap.prepared=dmap.error=0;
    dmap.owned=1;
    for(unsigned i=0;i<2;++i) WRITE32(request(i),3+i);
    if(READ32(request(0))!=3 || READ32(request(1))!=4) return -EIO_;
    return 0;
busy:
    maybe_drop_dma_gate(); return -EBUSY_;
}

static void observe_codec(void)
{
    uint32_t f=READ32(DAC+0x48)&0x3ff;
    if((f&0xff)!=(pathdiag.fifo&0xff)) ++pathdiag.fifo_moves;
    pathdiag.fifo=f;
    pathdiag.over|=READ32(DAC+0x50)&1u;
}

/* Follow the stock per-channel PAUSE/ack/disable sequence (0x2d360),
   but never poll forever. If idle cannot be established, quarantine the
   two static source-only channels instead of reusing their memory. */
static int stop_dma(void)
{
    if(!dmap.owned) return 1;
    int ok=1;
    for(unsigned i=0;i<2;++i) {
        uint32_t ch=channel(i);
        if(READ32(ch+8)&1) {
            WRITE32(ch,1);
            unsigned n=256;
            while(n && !(READ32(ch)&(1u<<16)) && (READ32(ch+8)&1)) --n;
            if(!n) {ok=0; continue;}
            WRITE32(ch+8,READ32(ch+8)&~1u);
            WRITE32(ch,0);
        }
        WRITE32(ch+12,DMA_W1C);
    }
    dmap.busy=dmap.cadence=0;
    if(!ok) {dmap.faulted=1; klog("audio","DMA","pause timeout; channels quarantined");}
    return ok;
}

static void release_dma(void)
{
    if(dmap.owned && !dmap.faulted && stop_dma()) {
        for(unsigned i=0;i<2;++i) {
            uint32_t ch=channel(i);
            WRITE32(request(i),dmap.route[i]);
            for(unsigned k=2;k<6;++k) WRITE32(ch+doff[k],dmap.saved[i][k]);
            WRITE32(ch+12,dmap.saved[i][1]&0x13);
            WRITE32(ch+8,dmap.saved[i][0]&~1u);
        }
        for(unsigned i=0;i<2;i++) page_free((uintptr_t)periods[i]);
        dmap.owned=0;
    }
    maybe_drop_dma_gate();
}

/* Standard DMA channels have no WRAP or linked-list mode. The block
 * interrupt advances a two-period software ring. Each fragment remains
 * paced by a real VBC request. Never publish a partly filled period. */
static void arm_period(uint32_t now)
{
    struct period *p=periods[dmap.active];
    for(unsigned i=0;i<2;i++) {
        uint32_t ch=channel(i);
        WRITE32(ch+12,DMA_W1C|DMA_ENABLE);
        WRITE32(ch+16,(uint32_t)(uintptr_t)p->lane[stream_channels==2 && !i]);
        WRITE32(ch+20,VBC+(i?0u:4u));
        WRITE32(ch+24,0x50300000u|BLOCK_SAMPLES*2);
        WRITE32(ch+28,p->frames*2);
    }
    if(!(READ32(0x80000008u)&DMA_IRQ)){
        WRITE32(0x80000008u,READ32(0x80000008u)|DMA_IRQ);
        dmap.irq_owned=1;
    }
    dmap.armed_ms=now;
    dmap.busy=1;
    ++pathdiag.armed;
    ++diag.blocks;
    diag.sent+=p->samples;
    diag.pad+=p->frames-p->samples;
    WRITE32(channel(0)+8,0x30001);
    WRITE32(channel(1)+8,0x30001);
}

/* SVC masks IRQs. Both trap and scheduler call this same retirement path.
 * If only one lane has finished, mask its done interrupt without clearing
 * the raw latch. The other lane will interrupt separately. */
static int retire_period(uint32_t now,int irq)
{
    if(!dmap.busy) return 0;
    unsigned a=READ32(channel(0)+12),b=READ32(channel(1)+12);
    if(!((a|b)&(DMA_RAW_ERR|DMA_RAW_DONE))) return 0;
    pathdiag.ch0=a;pathdiag.ch1=b;
    if((a|b)&DMA_RAW_ERR){
        WRITE32(channel(0)+12,0);
        WRITE32(channel(1)+12,0);
        dmap.error=1;
        return 1;
    }
    if(!(a&b&DMA_RAW_DONE) || ((READ32(channel(0)+8)|READ32(channel(1)+8))&1u)){
        if(a&DMA_RAW_DONE) WRITE32(channel(0)+12,0x10);
        if(b&DMA_RAW_DONE) WRITE32(channel(1)+12,0x10);
        return 1;
    }
    WRITE32(channel(0)+12,DMA_W1C);
    WRITE32(channel(1)+12,DMA_W1C);
    if(irq) ++dma_irqs; else ++dma_polled;
    ++pathdiag.completed;
    dmap.busy=0;
    dmap.active^=1;
    if(dmap.prepared){
        dmap.prepared=0;
        arm_period(now);
    }
    return 1;
}

__attribute__((noinline,used)) int audio_dma_irq(void)
{
    if(!(READ32(0x80000000u)&DMA_IRQ)) return 0;
    uint32_t now=HW_TIME();
    int capture=fm_dma_retire(now,1);
    return retire_period(now,1)|capture;
}

static void clear_banks(void)
{
    uint32_t ctl=READ32(VBC+0x18) & ~(VB_ON|VB_BANK1|VB_RAM);
    for(unsigned bank=0;bank<2;++bank) {
        WRITE32(VBC+0x18,ctl|VB_RAM|(bank?VB_BANK1:0));
        for(unsigned i=0;i<BLOCK_SAMPLES;++i) {WRITE32(VBC+4,0);WRITE32(VBC,0);}
    }
    WRITE32(VBC+0x18,ctl);
}

static void hw_stop(void)
{
    local_fm_stop();
    if(vbc_owned) {
        if(phase==PLAY) WRITE32(DAC+0x0c,READ32(DAC+0x0c)|0xc000);
        WRITE32(VBC+0x18,READ32(VBC+0x18)&~(VB_ON|VB_DA_DMA));
        /* Bypass only if the filter control was captured. A stream closed
           before RESET_WAIT must not alter an unrelated prior IIR state. */
        for(unsigned i=0;i<nchanges;++i)
            if(changes[i].addr==VBC+0x48 && (changes[i].mask&0xc00u)==0xc00u) {
                WRITE32(VBC+0x48,READ32(VBC+0x48)&~0xc00u);
                break;
            }
        WRITE32(VBC+0x1c4,READ32(VBC+0x1c4)&~2u);
        WRITE32(VBC+0x1c8,2);
    }
    release_dma();
    int ok=restore_cal();
    while(nchanges) {
        --nchanges;
        uint32_t a=changes[nchanges].addr, old, mask=changes[nchanges].mask;
        if(!read_reg(a,&old) || !write_reg(a,(old&~mask)|changes[nchanges].saved))
            ok=0;
    }
    cal_active=0; vbc_owned=0; phase=OFF;
    if(!ok || dmap.faulted) {restore_failed=1; klog("audio","restore","route quarantined");}
}

static int hw_start(int mute)
{
    if(!supported_board()) return -ENODEV_;
    if(restore_failed) return -EIO_;
    if(audio_pmu_boot.state!=2) return -EIO_; /* boot prerequisite; no PA when unsafe */
    requested_mute=(unsigned)mute;
    if(!setbits(CLK+0xb8,3,2) || !setbits(CLK+0xbc,7,2) ||
       !setbits(APB+0x2d8,1u<<18,1u<<18) ||
       !setbits(APB+0x1c4,0x764,0x764) ||
       !setbits(APB+0xa8,1u<<28,1u<<28) ||
       !setbits(0x8200140c,1,1)) goto io_error;
    if ((READ32(VBC+0x18)&0xf800u) || (READ32(DAC)&0xfu)) {
        hw_stop(); return -EBUSY_;
    }
    int dr=acquire_dma();
    if(dr<0) {hw_stop(); return dr;}
    vbc_owned=1;
    if(!setbits(VBC+0x18,0xfe00,0) ||
       !setbits(VBC+0x10,0xff00,(BLOCK_SAMPLES-1)<<8) ||
       !setbits(VBC+0x34,0xc,8) || !setbits(VBC+0x38,1,0) ||
       !setbits(VBC+0x1c4,3,2)) goto io_error;
    clear_banks();
    WRITE32(VBC+0x1c8,2);
    {
        if(!setbits(0x82001408,0x10,0x10)) goto io_error;
        dr=factory_board_idle();
        if(dr<0) { hw_stop(); return dr; }
        /* Normal ringtone trace: run the cleared VBC (198101782) before
           resetting the codec (198110647). Neither DMA channel nor any
           user PCM is armed; both banks contain only digital zero. */
        if(!setbits(VBC+0x14,0xec00,0) || !setbits(VBC+0x18,0x1ff,0) ||
           !setbits(VBC+0x18,VB_ON|VB_DA_DMA,VB_ON|VB_DA_DMA)) goto io_error;
    }
    /* Identical targeted reset strobes to stock 0x31c7e. */
    WRITE32(APB+0x1068,1u<<21);
    if(!setbits(0x82001414,0x40,0x40)) {
        WRITE32(APB+0x2068,1u<<21); goto io_error;
    }
    WRITE32(APB+0x2068,1u<<21);
    if(!setbits(0x82001414,0x40,0)) goto io_error;
    due=HW_TIME()+5u; phase=RESET_WAIT;
    return 0;
io_error:
    hw_stop(); return -EIO_;
}

static void clock_start(uint32_t now)
{
    /* VBENABLE's rising edge resets the hardware read address (§6.7.4.5).
       Never compare a pre-mute/pre-reset address to a new playback bank. */
    clkdiag.pos=READ32(VBC+0x20)&0xffff;
    previous_pos=clkdiag.pos&0xff;
    prev_wrap_ms=last_event=now;
    clkdiag.bank_size=READ32(VBC+0x10)&0xffff;
    clkdiag.control=READ32(VBC+0x18)&0xffff;
    clkdiag.irq_enable=READ32(VBC+0x1c4)&3;
    clkdiag.dac_config=READ32(DAC+0x0c)&0xffff;
    pathdiag.iis=READ32(DAC+8)&0xffff;
    pathdiag.sdm=READ32(DAC+0x10)&0xffff;
    pathdiag.vbarm=READ32(APB+0x44);
    pathdiag.loop=!!(READ32(VBC+0x14)&(1u<<13));
    pathdiag.sel=READ32(VBC+0x3c)&0x3ff;
    pathdiag.path=READ32(VBC+0x40)&0xff;
    pathdiag.gain=READ32(VBC+0x44)&0xffff;
    pathdiag.hp=READ32(VBC+0x48)&0xfff;
    observe_mute();
    observe_codec();
    dmap.cadence=0;
}

static void ack_dac(void)
{
    /* IRQ34 is a shared active-high source; its raw INTC register is RO.
       Clear only the actual VBC DAC latch, write-one-to-clear. The raw line
       can be immediately high again: it is not a counter of completed banks. */
    clkdiag.irq0=!!(READ32(0x80001004)&(1u<<2));
    if(clkdiag.irq0) WRITE32(VBC+0x1c8,2);
    clkdiag.irq1=!!(READ32(0x80001004)&(1u<<2));
}

static int bank_ready(uint32_t now)
{
    /* The VBC resets each channel's READ address on a bank switch, even if
       a held interrupt or an unrelated source obscures the raw IRQ edge.
       Repeated polls of one bank must never drain PCM. A delayed observer
       can miss a wrap; do not synthesize missed completions or write twice. */
    clkdiag.pos=READ32(VBC+0x20)&0xffff;
    unsigned pos=clkdiag.pos&0xff, prev=previous_pos;
    previous_pos=pos;
    if(pos>clkdiag.max) clkdiag.max=pos;
    if(pos!=prev) ++clkdiag.moves;
    if(pos>=BLOCK_SAMPLES) ++clkdiag.invalid;
    else if(prev<BLOCK_SAMPLES && pos<prev) {
        uint32_t interval=now-prev_wrap_ms;
        prev_wrap_ms=now; clkdiag.period_ms=interval; ++clkdiag.wraps;
        observe_mute();
        ack_dac();
        /* Real hardware wraps remain the only completion source.
           160 samples at 8 kHz = 20 ms, at 44.1 kHz = 3.628 ms,
           at 48 kHz = 3.333 ms.
           Integer milliseconds and polling jitter require a small
           tolerance; unexpected faster edges must not drain PCM. */
        unsigned minimum=(BLOCK_SAMPLES*1000u/stream_rate)*4u/5u;
        if(minimum<3u) minimum=3u;
        if(interval>=minimum && now-last_event>=minimum) {
            last_event=now;
            ++clkdiag.valid_wraps; clkdiag.valid_ms+=interval;
            return 1;
        }
        ++clkdiag.fast;
    }
    if(now-last_event>=250) {
        ack_dac();
        klog("audio","VBC",clkdiag.fast ? "DAC bank clock too fast" :
             clkdiag.moves ? "DAC bank counter did not wrap" : "DAC read counter stalled");
        return -ETIMEDOUT_;
    }
    return 0;
}

static void hw_mute(int on)
{
    requested_mute=(unsigned)on;
    if(phase!=PLAY) return;
    WRITE32(DAC+0x0c,READ32(DAC+0x0c)|0xc000);
    WRITE32(VBC+0x18,READ32(VBC+0x18)&~(VB_ON|VB_DA_DMA));
    if(!stop_dma()) return;
    clear_banks();
    WRITE32(VBC+0x1c8,2);
    WRITE32(VBC+0x18,READ32(VBC+0x18)|VB_ON|VB_DA_DMA);
    if(!on) WRITE32(DAC+0x0c,READ32(DAC+0x0c)&~0x4000u);
    clock_start(HW_TIME());
}

static int hw_ready(void)
{
    uint32_t now=HW_TIME(), s;
    if(phase==PLAY) {
        if(dmap.faulted) return -EIO_;
        int bc=bank_ready(now);
        if(bc<0) return bc;
        if(bc) dmap.cadence=1;
        observe_codec();
        retire_period(now,0);
        if(dmap.error) return -EIO_;
        if(dmap.busy && now-dmap.armed_ms>=250) return -ETIMEDOUT_;
        if(requested_mute || dmap.prepared) return 0;
        if(!dmap.busy && !dmap.cadence) return 0;
        return 1;
    }
    if(phase==OFF || (int32_t)(now-due)<0) return 0;
    switch(phase) {
    case RESET_WAIT:
        /* Stock starts in IDLE with the analogue route off. Arm the
           soft-mute facility only after the path comes up; don't create
           a synthetic mute/unmute transition before the clocks exist. */
        if(!setbits(DAC+0x0c,0xffff,0x01a0 | rate_mode(stream_rate)) ||
           /* Stock config uses 24-bit I2S slots at both serial endpoints.
              The memory-facing input remains signed 16-bit PCM. Choose
              direct VBC DAC data with EQ/ALC bypass, no digital boost. */
           !setbits(DAC+0x08,0x198,0x180) ||
           !setbits(VBC+0x3c,0x2ac,0) || !setbits(VBC+0x40,0xff,0) ||
           !setbits(VBC+0x48,0xfff,0x17f) ||
           !setbits(DAC+0x10,0xffff,0x100) || !setbits(DAC+0x14,0x3ff,8) ||
           !setbits(DAC+0x1c,1,0) || /* never send ADC loop-test into DAC */
           !setbits(0x82001408,0x10,0x10) ||
           !setbits(0x82001380,0x8000,0x8000) ||
           !setbits(0x82001380,0x2000,0x2000) ||
           !setbits(0x82001380,0x0200,0x0200) ||
           !setbits(0x82001390,0x2000,0x2000) || !setbits(0x82001390,0x1000,0x1000) ||
           !setbits(0x82001390,0x800,0x800) || !setbits(0x82001390,0xf,0xd) ||
           !read_reg(0x820013d4,&s)) return -EIO_;
        pathdiag.analog_cal_before=s; pathdiag.analog_cal_valid|=1;
        if((s & 0x1400)==0x1400) {
            if(!post_cal()) return -EIO_;
            phase=BIAS_WAIT; due=now+5u; return 0;
        }
        if(!setbits(0x820013ac,0x11,1) || !setbits(0x820013bc,1,0) ||
           !begin_cal()) return -EIO_;
        phase=CAL_PREP; due=now+10; return 0;
    case CAL_PREP:
        if(!write_reg(0x820013d4,0x6006) || !write_reg(0x820013d4,0xe006))
            return -EIO_;
        phase=CAL_WAIT; due=now+10; deadline=now+120; return 0;
    case CAL_WAIT:
        if(!read_reg(0x820013d4,&s)) return -EIO_;
        if((s & 0x1400)!=0x1400) {
            due=now+2;
            if((int32_t)(now-deadline)>=0) {
                klog("audio","codec","calibration timeout");
                return -ETIMEDOUT_;
            }
            return 0;
        }
        if(!restore_cal() || !post_cal()) return -EIO_;
        phase=BIAS_WAIT; due=now+5u; return 0;
    case BIAS_WAIT:
        if(!enable_speaker()) return -EIO_;
        if(!setbits(DAC+0x0c,0xc000,requested_mute ? 0xc000 : 0x8000)) return -EIO_;
        if(!apply_normal_profile() || !verify_route()) {
            klog("audio","codec","speaker route readback mismatch"); return -EIO_;
        }
        if(!setbits(DAC+0x0c,0xc000,requested_mute?0xc000:0x8000)) return -EIO_;
        WRITE32(VBC+0x1c8,2);
        phase=PLAY; clock_start(now); return 0;
    default: return -EIO_;
    }
}

static void prepare_period(struct period *p)
{
    unsigned stereo=stream_channels==2;
    unsigned n=count<period_frames?count:period_frames;
    unsigned gain=audio_pcm_gain;
    p->samples=n;
    p->frames=BLOCK_SAMPLES;
    while(p->frames<n) p->frames+=BLOCK_SAMPLES;
    if(n && n<p->frames && !draining) ++short_periods;
    for(unsigned i=0;i<p->frames;i++) {
        int a=0;
        for(unsigned lane=0;lane<=stereo;lane++){
            int s=0;
            if(i<n){
                s=audio_scale_pcm(*sample_at(rd),gain);
                rd=(rd+1)&(capacity-1);
            }
            p->lane[lane][i]=(int16_t)s;
            if(s) ++pathdiag.nz;
            unsigned peak=(unsigned)(s<0?-s:s);
            if(peak>pathdiag.peak) pathdiag.peak=peak;
            if(!lane) a=s;
            else if(a && !s) ++pathdiag.port0;
            else if(s && !a) ++pathdiag.port1;
            else if(a && a==s) ++pathdiag.same;
            else if(a && a==-s) ++pathdiag.opposite;
        }
    }
    count-=n;
    for(unsigned i=0;i<=stereo;i++)
        clean_invalidate_dcache_range(p->lane[i],p->lane[i]+p->frames);
}

static void pump_periods(void)
{
    if(!dmap.busy){
        if(draining && !count && drain_zeros==2){
            local_pcm_abort();
            return;
        }
        if(draining && !count) ++drain_zeros;
        dmap.cadence=0;
        prepare_period(periods[dmap.active]);
        arm_period(HW_TIME());
    }
    if(count>=period_frames || (draining && count)){
        prepare_period(periods[dmap.active^1u]);
        dmap.prepared=1;
    }
}
