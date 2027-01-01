/* Playback-only PCM service. All entry points run in serialized kernel
   context. Hardware consumption, never a game timer, advances the queue. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/layout.h"
#include "pios/proc.h"
#define PIOS_AUDIO_DRIVER 1
#include "pios/audio.h"
#include "local_audio.h"
#include "pios/radio.h"

#define BLOCK_SAMPLES 160u
#include "pios/memory.h"

/* Separate the scheduler-facing stream from the actual board writes so
   tests can inject explicit DAC-completion events without claiming sound. */
static int hw_start(int mute);
static int hw_ready(void);
static void pump_periods(void);
static void hw_mute(int on);
static void hw_stop(void);
static int fm_dma_retire(uint32_t now,int irq);
static void fm_dma_poll(void);
static const char *hw_stage(void);
static int owner, muted, fault, draining;
static unsigned drain_zeros;
static uint32_t drain_deadline;
extern uint32_t sys_timer_ms(void);
/* Stock-confirmed analog boot policy. Cached evidence only;
   separate from per-stream state and never reset by audio_close/open. */
static struct {
    unsigned state, error, writes, ramp, valid_before, valid_after, failed_addr, watchdog_before, watchdog_after;
    uint16_t before[7], after[7];
} audio_pmu_boot;
static int audio_pmu_boot_report(char *out, unsigned cap)
{
    const char *status=audio_pmu_boot.state==2?"PASS":audio_pmu_boot.state==3?"STOP":"NOT-RUN";
    return snprintf(out,cap,
       "PMU-BOOT %s error=%u addr=%08x writes=%u ramp=%u valid=%02x/%02x wdg=%04x/%04x\n"
       "pmu before 1408=%04x 140c=%04x 1410=%04x 1534=%04x 151c=%04x 14c4=%04x 1478=%04x\n"
       "pmu after  1408=%04x 140c=%04x 1410=%04x 1534=%04x 151c=%04x 14c4=%04x 1478=%04x\n",
       status,audio_pmu_boot.error,audio_pmu_boot.failed_addr,audio_pmu_boot.writes,audio_pmu_boot.ramp,
       audio_pmu_boot.valid_before,audio_pmu_boot.valid_after,audio_pmu_boot.watchdog_before,audio_pmu_boot.watchdog_after,
       audio_pmu_boot.before[0],audio_pmu_boot.before[1],audio_pmu_boot.before[2],audio_pmu_boot.before[3],audio_pmu_boot.before[4],audio_pmu_boot.before[5],audio_pmu_boot.before[6],
       audio_pmu_boot.after[0],audio_pmu_boot.after[1],audio_pmu_boot.after[2],audio_pmu_boot.after[3],audio_pmu_boot.after[4],audio_pmu_boot.after[5],audio_pmu_boot.after[6]);
}

static struct radio_stream fm_stats;
static unsigned rd, count;
static unsigned stream_channels=1, stream_rate=AUDIO_RATE;
/* Pinned kernel pages, never user mappings or swap. Allocate the queue
 * on first write, after format negotiation. Keep at least 64 ms of PCM. */
#define PAGE_SAMPLES (PAGE_SIZE / 2u)
static int16_t *ring[4];
static unsigned capacity;
static int queue_init(void)
{
    unsigned n=1024;
    while(n*1000u < 64u*stream_rate*stream_channels) n*=2;
    for(unsigned i=0;i*PAGE_SAMPLES<n;i++){
        ring[i]=(int16_t *)page_alloc_for(MEM_AUDIO);
        if(!ring[i]){
            while(i) page_free((uintptr_t)ring[--i]);
            return -ENOMEM_;
        }
    }
    capacity=n;
    return 0;
}
static void queue_release(void)
{
    for(unsigned i=0;i*PAGE_SAMPLES<capacity;i++)
        page_free((uintptr_t)ring[i]);
    capacity=0;
}
static int16_t *sample_at(unsigned i)
{
    return ring[i/PAGE_SAMPLES]+i%PAGE_SAMPLES;
}
static unsigned dma_irqs, dma_polled, period_frames, short_periods;
/* Last stream remains inspectable after close or remote hangup. These
   counters never imply acoustic output; sent means submitted to the DAC. */
static struct audio_diag {
    unsigned polls, blocks, accepted, sent, full, discarded, last_pid, pad;
    const char *stage;
} diag;
/* Persists after close/fault. Counter is the READ position of the DAC,
   not the number of samples the application or the ARM has written. */
static struct dac_clock_diag {
    unsigned pos, max, moves, wraps, fast, invalid, period_ms, irq0, irq1;
    unsigned bank_size, control, irq_enable, dac_config, valid_wraps, valid_ms;
} clkdiag;
/* Transfer completion is independent of a running DAC read counter.
   Neither DMA completion nor codec FIFO motion proves acoustic output. */
static struct audio_path_diag {
    unsigned armed, completed, nz, peak, ch0, ch1;
    unsigned iis, hp, sel, path, gain, fifo, fifo_moves, over, ana, sdm, vbarm, loop;
    unsigned pre_ana, pre_mix, mix, out, ampen, top, sdm1, adloop, mute_state, mute_seen;
    unsigned port0,port1,same,opposite;
    unsigned bias,pga,common,ref,aux0,aux1,amod,aclock,pmu0,pmu1,ddif;
    unsigned idle_pre,idle_after,idle_play,idle_reads;
    unsigned analog_valid, analog_cal_before, analog_cal_play, analog_cal_valid;
    uint16_t analog_full[18];
} pathdiag;
unsigned local_pcm_snapshot(char *out, unsigned cap)
{
    if (!out || !cap) return 0;
    const char *state = !diag.last_pid ? "idle" : fault ? "error" :
                        owner ? "open" : draining ? "draining" : "closed";
    const char *stage = (owner || draining) && !fault ? hw_stage() :
                        diag.stage ? diag.stage : "off";
    int n = snprintf(out, cap,
        "%s pid=%u stage=%s mute=%u err=%d\n"
        "polls=%u blocks=%u in=%u sent=%u queued=%u full=%u discarded=%u\n"
        "dacpos=%x max=%u moves=%u wraps=%u fast=%u invalid=%u dt_ms=%u irq_before=%u after=%u\n"
        "size=%x ctrl=%x irqen=%x dac=%x channels=%u rate=%u\n"
        "cadence valid=%u ms=%u\n"
        "period=%u irq31=%u polled=%u partial=%u\n"
        "dma=%u/%u nz=%u peak=%u irq3=%x irq4=%x\n"
        "iis=%x hp=%x sel=%x path=%x dg=%x fifo=%x moves=%u ov=%x pa=%x\n"
        "sdm=%x vbarm=%x loop=%x\n"
        "before=%x/%x mix=%x out=%x amps=%x top=%x sdm1=%x adloop=%u mute_hw=%u seen=%x\n"
        "stereo_frames only0=%u only1=%u same=%u opposite=%u\n"
        "adie bias=%x pga=%x common=%x ref=%x aux=%x/%x mod=%x clocks=%x pmu=%x/%x ddif=%x\n"
        "board_idle13a8 before=%x after=%x play=%x reads=%x\n",
        state, diag.last_pid, stage, (unsigned)muted, fault, diag.polls,
        diag.blocks, diag.accepted, diag.sent, count, diag.full, diag.discarded,
        clkdiag.pos, clkdiag.max, clkdiag.moves, clkdiag.wraps, clkdiag.fast,
        clkdiag.invalid, clkdiag.period_ms, clkdiag.irq0, clkdiag.irq1,
        clkdiag.bank_size, clkdiag.control, clkdiag.irq_enable, clkdiag.dac_config, stream_channels, stream_rate,
        clkdiag.valid_wraps,clkdiag.valid_ms,
        period_frames,dma_irqs,dma_polled,short_periods,
        pathdiag.completed, pathdiag.armed, pathdiag.nz, pathdiag.peak,
        pathdiag.ch0, pathdiag.ch1, pathdiag.iis, pathdiag.hp, pathdiag.sel,
        pathdiag.path, pathdiag.gain, pathdiag.fifo, pathdiag.fifo_moves,
        pathdiag.over, pathdiag.ana, pathdiag.sdm, pathdiag.vbarm, pathdiag.loop,
        pathdiag.pre_ana, pathdiag.pre_mix, pathdiag.mix, pathdiag.out, pathdiag.ampen,
        pathdiag.top, pathdiag.sdm1, pathdiag.adloop, pathdiag.mute_state, pathdiag.mute_seen,
        pathdiag.port0,pathdiag.port1,pathdiag.same,pathdiag.opposite,
        pathdiag.bias,pathdiag.pga,pathdiag.common,pathdiag.ref,pathdiag.aux0,pathdiag.aux1,
        pathdiag.amod,pathdiag.aclock,pathdiag.pmu0,pathdiag.pmu1,pathdiag.ddif,
        pathdiag.idle_pre,pathdiag.idle_after,pathdiag.idle_play,pathdiag.idle_reads);
    if(n<0) return 0;
    if((unsigned)n>=cap) return cap-1;
    unsigned used=(unsigned)n;
    n=audio_pmu_boot_report(out+used,cap-used);
    if(n<0)return used;
    if((unsigned)n>=cap-used)return cap-1;
    used+=(unsigned)n;
    n=snprintf(out+used,cap-used,
        "cal before=%x play=%x valid=%x analog mask=%x\n",
        pathdiag.analog_cal_before,pathdiag.analog_cal_play,pathdiag.analog_cal_valid,pathdiag.analog_valid);
    if(n<0) return used;
    if((unsigned)n>=cap-used) return cap-1;
    used+=(unsigned)n;
    for(unsigned i=0;i<18;++i) {
        n=snprintf(out+used,cap-used,"%s%04x%s",i?" ":"analog ",pathdiag.analog_full[i],i==17?"\n":"");
        if(n<0) return used;
        if((unsigned)n>=cap-used) return cap-1;
        used+=(unsigned)n;
    }
    n=snprintf(out+used,cap-used,
        "pcm padded_frames=%u\n"
        "fm blocks=%u samples=%u delivered=%u dropped=%u irq=%u poll=%u elapsed_ms=%u min_ms=%u max_ms=%u possible_gaps=%u error=%d\n",
        diag.pad,fm_stats.blocks,fm_stats.samples,fm_stats.delivered,fm_stats.dropped,
        fm_stats.irq,fm_stats.polled,fm_stats.elapsed_ms,fm_stats.min_block_ms,
        fm_stats.max_block_ms,fm_stats.stalls,fm_stats.error);
    if(n<0)return used;
    if((unsigned)n>=cap-used)return cap-1;
    return used+(unsigned)n;
}

/* Datasheet DAC_SRC_CTL §11.5.2.4, modes 10/6/5/3/2/1.
 * All six rates use the same bypassed signal path and unity-gain
 * PCM as the confirmed 8 kHz speaker route. No experimental filters. */
static unsigned rate_mode(unsigned rate)
{
    switch (rate) {
    case 8000: return 10;
    case 16000: return 6;
    case 22050: return 5;
    case 32000: return 3;
    case 44100: return 2;
    case 48000: return 1;
    default: return 0;
    }
}
int local_pcm_busy(void) { return owner || draining; }

__attribute__((noinline,used)) int local_pcm_open(int pid, int mute)
{
    if (pid <= 0) return -EINVAL_;
    if (local_pcm_busy()) return -EBUSY_;
    diag = (struct audio_diag){.last_pid = (unsigned)pid, .stage = "open"};
    clkdiag = (struct dac_clock_diag){0};
    pathdiag = (struct audio_path_diag){0};
    dma_irqs=dma_polled=short_periods=0;
    stream_rate=AUDIO_RATE;
    stream_channels=1;
    muted=!!mute;
    int rc = hw_start(muted);
    if (rc < 0) { fault = rc; return rc; }
    rd = count = 0;
    fault = 0;
    owner = pid;
    return 0;
}

__attribute__((noinline,used)) int local_pcm_set_channels(int pid, unsigned n)
{
    if (!owner || owner!=pid) return -EBADF_;
    if (fault) return fault;
    if (n!=1 && n!=2) return -EINVAL_;
    if (diag.accepted && n!=stream_channels) return -EBUSY_;
    stream_channels=n;
    return 0;
}

__attribute__((noinline,used)) int local_pcm_set_rate(int pid, unsigned rate)
{
    if (!owner || owner!=pid) return -EBADF_;
    if (fault) return fault;
    if (!rate_mode(rate)) return -EINVAL_;
    if (rate==stream_rate) return 0;
    if (diag.accepted) return -EBUSY_;
    hw_stop();
    stream_rate=rate;
    clkdiag=(struct dac_clock_diag){0};
    pathdiag=(struct audio_path_diag){0};
    diag.blocks=0;
    int rc=hw_start(muted);
    if(rc<0) fault=rc;
    return rc;
}

/* Explicit abort, shutdown, mute while draining or failed hardware. */
__attribute__((noinline,used)) void local_pcm_abort(void)
{
    if ((owner || draining) && !fault) {
        diag.stage=hw_stage();
        hw_stop();
    }
    diag.discarded += count;
    queue_release();
    owner=draining=0;
    rd=count=0;
}
void local_pcm_close(void)
{
    local_fm_stop();
    if (!owner) return;
    if (fault || muted || !diag.accepted) {
        local_pcm_abort();
        return;
    }
    /* A close is nonblocking. Finish queued fragments plus two zero
       banks for the hardware ping-pong tail. Exclusive ownership remains
       with the draining backend, and no unbounded waits are permitted.
       1,024 mono frames at 8 kHz take 128 ms plus startup/tail. */
    owner=0;
    draining=1;
    drain_zeros=0;
    drain_deadline=sys_timer_ms()+500u;
}

long local_pcm_write(const void *pcm, unsigned bytes)
{
    if (!owner) return -EBADF_;
    if (fault) return fault;
    unsigned ch=stream_channels, frame_bytes=2u*ch;
    if (bytes & (frame_bytes-1)) return -EINVAL_;
    if (!bytes) return 0;
    if (!pcm) return -EFAULT_;
    if (muted) {
        diag.discarded+=bytes/frame_bytes;
        return bytes;
    }
    if(!capacity && queue_init()<0) return -ENOMEM_;
    unsigned n = bytes / frame_bytes, room = capacity/ch - count;
    if (!room) { ++diag.full; return -EAGAIN_; }
    if (n > room) n = room;
    const uint8_t *p = pcm;
    unsigned pos = (rd + count*ch) & (capacity - 1);
    for (unsigned i=0; i<n*ch; ++i) {
        *sample_at(pos) = (int16_t)(p[2*i] | ((unsigned)p[2*i+1] << 8));
        pos = (pos + 1) & (capacity - 1);
    }
    count += n;
    diag.accepted += n;
    return (long)(frame_bytes*n);
}

__attribute__((noinline,used)) void local_pcm_poll(void)
{
    if ((!owner && !draining) || fault) return;
    if (draining && (int32_t)(sys_timer_ms()-drain_deadline)>=0) {
        local_pcm_abort();
        fault=-ETIMEDOUT_;
        klog("audio","drain","timeout");
        return;
    }
    ++diag.polls;
    fm_dma_poll();
    int ready = hw_ready();
    if (!ready) return;
    if (ready < 0) {
        diag.stage = hw_stage();
        diag.discarded += count;
        rd = count = 0;
        hw_stop();
        fault = ready;
        queue_release();
        draining=0;
        klog("audio", "playback", "device did not become ready");
        return;
    }
    pump_periods();
}

void local_pcm_mute(int on)
{
    local_fm_stop();
    muted=!!on;
    diag.discarded += count;
    rd = count = 0;
    if (muted && draining) local_pcm_abort();
    else if (owner && !fault) hw_mute(muted);
}

#include "sc6531e.h"
#include "mic_hw.h"

/* ADC0 is shared with the microphone. Keep the stock-verified FM mux
 * and analog playback path unchanged; never route microphone bias here.
 * Five completed 20 ms blocks can wait behind a busy PAN task. The IRQ re-arms the next slot
 * before a consumer syscall runs; only completed blocks are exposed.
 * A standard DMA channel supports several fragments per block, not
 * linked lists. The 160-frame hardware request size is unchanged. */
#define FM_PAGES 2u
#define FM_SLOTS 6u
struct fm_ring { int16_t pcm[FM_SLOTS][RADIO_DMA_PERIOD]; };
_Static_assert(sizeof(struct fm_ring)<=FM_PAGES*PAGE_SIZE,"FM ring exceeds allocation");
static struct fm_ring *fm_ring;
static unsigned fm_dma,fm_slot,fm_head,fm_ready,fm_pos,fm_started;
static uint32_t fm_saved[5],fm_first_ms,fm_arm_ms;
static const uint32_t fm_regs[]={VBC+0x10,VBC+0x3c,VBC+0x80,VBC+0x84,APB+0x1c4};
static const uint32_t fm_masks[]={255,3,63,65535,24};
static int fm_dma_arm(uint32_t now)
{
    if(!fm_dma || mic_bad || READ32(MIC_DMA_BASE+8)&1u)return 0;
    int16_t *p=fm_ring->pcm[fm_slot];
    clean_invalidate_dcache_range(p,p+RADIO_DMA_PERIOD);
    WRITE32(MIC_DMA_BASE+8,0x30000u);
    WRITE32(MIC_DMA_BASE+12,DMA_W1C|DMA_ENABLE);
    WRITE32(MIC_DMA_BASE+16,VBC+8u);
    WRITE32(MIC_DMA_BASE+20,(uint32_t)(uintptr_t)p);
    WRITE32(MIC_DMA_BASE+24,0x50100000u|RADIO_PERIOD*2u);
    WRITE32(MIC_DMA_BASE+28,RADIO_DMA_PERIOD*2u);
    if(READ32(MIC_DMA_BASE+16)!=VBC+8u ||
       READ32(MIC_DMA_BASE+20)!=(uintptr_t)p ||
       READ32(MIC_DMA_BASE+24)!=(0x50100000u|RADIO_PERIOD*2u) ||
       READ32(MIC_DMA_BASE+28)!=RADIO_DMA_PERIOD*2u)return 0;
    if(!(READ32(0x80000008u)&DMA_IRQ))
        WRITE32(0x80000008u,READ32(0x80000008u)|DMA_IRQ);
    fm_arm_ms=now;
    WRITE32(MIC_DMA_BASE+8,0x20001u);
    return 1;
}
static void fm_dma_fault(int error)
{
    fm_stats.error=error;
    /* Fault retirement is IRQ-safe. Leave stop/release to the scheduler
       or owner and mask this channel's interrupt until then. */
    WRITE32(MIC_DMA_BASE+12,0x00u);
}
static int fm_dma_retire(uint32_t now,int irq)
{
    if(!fm_dma || fm_stats.error)return 0;
    unsigned status=READ32(MIC_DMA_BASE+12);
    if(status&DMA_RAW_ERR){fm_dma_fault(-EIO_);return 1;}
    if(!(status&DMA_RAW_DONE))return 0;
    if(READ32(MIC_DMA_BASE+8)&1u){
        WRITE32(MIC_DMA_BASE+12,0x10u);
        return 1;
    }
    unsigned elapsed=now-fm_arm_ms;
    /* The first block may have occupied a partly filled hardware bank.
       Compare completion-to-completion after that initial block. */
    if(fm_started){
        fm_stats.elapsed_ms=now-fm_first_ms;
        if(!fm_stats.min_block_ms || elapsed<fm_stats.min_block_ms)
            fm_stats.min_block_ms=elapsed;
        if(elapsed>fm_stats.max_block_ms)fm_stats.max_block_ms=elapsed;
        /* A long gap is evidence of a potential discontinuity only.
           Do not translate it to a made-up number of lost samples. */
        if(elapsed>2u*fm_stats.min_block_ms+4u)++fm_stats.stalls;
    }else{fm_first_ms=now;fm_started=1;}
    ++fm_stats.blocks;
    fm_stats.samples+=RADIO_DMA_PERIOD;
    if(irq)++fm_stats.irq;else ++fm_stats.polled;
    ++fm_ready;
    fm_slot=(fm_slot+1u)%FM_SLOTS;
    if(fm_ready==FM_SLOTS){
        fm_stats.dropped+=RADIO_DMA_PERIOD-fm_pos;
        fm_pos=0;
        fm_head=(fm_head+1u)%FM_SLOTS;
        --fm_ready;
    }
    if(!fm_dma_arm(now))fm_dma_fault(-EIO_);
    return 1;
}
static void fm_dma_poll(void)
{
    if(!fm_dma || fm_stats.error)return;
    unsigned now=HW_TIME();
    fm_dma_retire(now,0);
    if((READ32(VBC+0x3c)&3)!=1)fm_dma_fault(-EIO_);
    else if(now-fm_arm_ms>250u)fm_dma_fault(-ETIMEDOUT_);
}
__attribute__((noinline,used)) void local_fm_status(struct radio_stream *out)
{
    *out=fm_stats;
    out->version=RADIO_STREAM_VERSION;
    out->active=fm_dma;
}
void local_fm_stop(void)
{
    if(!fm_dma)return;
    WRITE32(VBC+0x18,READ32(VBC+0x18)&~MIC_VB_DMA);
    int ok=mic_dma_release();
    if(!ok)mic_bad=1;
    for(unsigned i=5;i--;)
        WRITE32(fm_regs[i],(READ32(fm_regs[i])&~fm_masks[i])|fm_saved[i]);
    /* DMA that cannot be stopped quarantines its destination pages. */
    if(ok){
        clean_invalidate_dcache_range(fm_ring,(uint8_t *)fm_ring+sizeof *fm_ring);
        memset(fm_ring,0,sizeof *fm_ring);
        clean_invalidate_dcache_range(fm_ring,(uint8_t *)fm_ring+sizeof *fm_ring);
        if(page_free_run(MEM_AUDIO,(uintptr_t)fm_ring,FM_PAGES))mic_bad=1;
    }
    fm_ring=0;
    fm_dma=fm_ready=0;
}
__attribute__((noinline,used)) int local_fm_period(int pid,void *out,unsigned bytes)
{
    if(!owner || pid!=owner) return -EBADF_;
    if(!out || bytes<RADIO_PERIOD*2u || (bytes&1u))return -EINVAL_;
    if(fault || mic_bad) return -EIO_;
    if(phase!=PLAY || muted) return -EAGAIN_;
    if(!fm_dma){
        if(READ32(VBC+0x18)&MIC_VB_DMA) return -EBUSY_;
        fm_ring=(struct fm_ring *)page_alloc_run(MEM_AUDIO,FM_PAGES,0,0x14374000u);
        if(!fm_ring)return -ENOMEM_;
        uintptr_t p=(uintptr_t)fm_ring;
        if(p<0x14000000u || p+sizeof *fm_ring>0x14374000u || (p&31u)){
            page_free_run(MEM_AUDIO,p,FM_PAGES);fm_ring=0;return -EIO_;
        }
        int rc=mic_dma_acquire();
        if(rc<0){
            if(mic_channel)mic_dma_release();
            page_free_run(MEM_AUDIO,p,FM_PAGES);fm_ring=0;return rc;
        }
        fm_dma=1;fm_slot=fm_head=fm_ready=fm_pos=fm_started=0;
        fm_stats=(struct radio_stream){.version=RADIO_STREAM_VERSION};
        static const uint32_t values[]={MIC_BLOCK-1,1,0,0x1818,24};
        for(unsigned i=0;i<5;i++) fm_saved[i]=READ32(fm_regs[i])&fm_masks[i];
        for(unsigned i=0;i<5;i++){
            WRITE32(fm_regs[i],(READ32(fm_regs[i])&~fm_masks[i])|values[i]);
            if((READ32(fm_regs[i])&fm_masks[i])!=values[i])goto fail;
        }
        if(!fm_dma_arm(HW_TIME()))goto fail;
        WRITE32(VBC+0x18,READ32(VBC+0x18)|MIC_VB_DMA);
        return -EAGAIN_;
    }
    fm_dma_poll();
    if(fm_stats.error){
        int rc=fm_stats.error;
        local_fm_stop();
        return rc;
    }
    if(!fm_ready)return -EAGAIN_;
    int16_t *p=fm_ring->pcm[fm_head];
    unsigned n=RADIO_DMA_PERIOD-fm_pos;
    if(n>bytes/2u)n=bytes/2u;
    /* Only this completed slot, never the active DMA destination. */
    if(!fm_pos)clean_invalidate_dcache_range(p,p+RADIO_DMA_PERIOD);
    memcpy(out,p+fm_pos,n*2u);
    fm_stats.delivered+=n;
    fm_pos+=n;
    if(fm_pos==RADIO_DMA_PERIOD){
        fm_pos=0;
        fm_head=(fm_head+1u)%FM_SLOTS;
        --fm_ready;
    }
    return n*2u;
fail:
    fm_stats.error=-EIO_;
    local_fm_stop();
    return -EIO_;
}
