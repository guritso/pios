/* Microphone policy and exclusive capture stream. No microphone power
 * at boot, on an enable control, or on a zero-length read. A valid,
 * local open reserves the path; an explicit read begins capture.
 */
#include <stdint.h>
#include <string.h>
#include "pios.h"
#include "pios/proc.h"
#define PIOS_AUDIO_DRIVER
#include "pios/mic.h"
#include "local_audio.h"
#include "mic_hw_api.h"

#define CAPTURE_RING 1024u
static int16_t ring[CAPTURE_RING];
static unsigned lane,head,count,rate=MIC_RATE_DEFAULT,gain=7,settle,overruns;
static int enabled, owner, active, revoked, error, hw_failed;
static int32_t low;
static unsigned cut;

static int valid_rate(unsigned hz)
{
    return hz==8000 || hz==12000 || hz==16000 || hz==24000 ||
           hz==32000 || hz==48000;
}
static void discard(void)
{
    memset(ring,0,sizeof ring);
    head=count=0;
    low=0;
    settle=rate/8; /* discard the first 125 ms after bias/gain change */
    cut=rate>32000?7:rate>16000?6:rate>8000?5:4;
}
static void stop_capture(int cause)
{
    if(active && !mic_hw_stop()){
        hw_failed=1;
        if(!cause)cause=-EIO_;
    }
    active=0;
    discard();
    if(cause)error=cause;
}
int mic_codec_busy(void)
{
    /* No capture and local playback can share the physical VBC.
       A failed restoration also prevents opening a new analog path. */
    return (owner && !revoked)||hw_failed||mic_hw_faulted();
}
__attribute__((noinline,used)) int mic_control(unsigned op,unsigned arg,struct pios_mic_info *out)
{
    if(op==MICIO_GET){
        if(arg || !out)return -EINVAL_;
        int e=error;
        if(!e)e=mic_hw_available();
        *out=(struct pios_mic_info){
            MIC_INFO_VERSION,(uint32_t)enabled,(uint32_t)active,rate,gain,
            (uint32_t)owner,e,overruns
        };
        return 0;
    }
    if(out)return -EINVAL_;
    if(op==MICIO_ENABLE){
        if(arg>1)return -EINVAL_;
        if(!arg){
            enabled=0;
            if(owner)revoked=1;
            stop_capture(0);
            return hw_failed?-EIO_:0;
        }
        int rc=mic_hw_available();
        if(rc<0 || hw_failed)return rc<0?rc:-EIO_;
        enabled=1; /* policy only; no MMIO writes */
        return 0;
    }
    if(op==MICIO_GAIN){
        if(arg>7)return -EINVAL_;
        if(active){
            int rc=mic_hw_gain(arg);
            if(rc<0){revoked=1;stop_capture(rc);return rc;}
            discard();
        }
        gain=arg;
        return 0;
    }
    return -EINVAL_;
}
__attribute__((noinline,used)) int mic_open(int pid)
{
    if(pid<=0)return -EINVAL_;
    if(!enabled)return -EACCES_;
    if(owner || local_pcm_busy())return -EBUSY_;
    if(hw_failed)return -EIO_;
    int rc=mic_hw_available();
    if(rc<0)return rc;
    owner=pid;lane=1;
    rate=MIC_RATE_DEFAULT;
    revoked=active=error=0;
    overruns=0;discard();
    return 0;
}
__attribute__((noinline,used)) int mic_set_lane(int pid,unsigned selected)
{
    if(!owner||pid!=owner)return -EBADF_;
    if(revoked||!enabled)return -EACCES_;
    if(selected>1)return -EINVAL_;
    if(active)return -EBUSY_;
    lane=selected;return 0;
}
__attribute__((noinline,used)) int mic_set_rate(int pid,unsigned hz)
{
    if(!owner||pid!=owner)return -EBADF_;
    if(revoked||!enabled)return -EACCES_;
    if(!valid_rate(hz))return -EINVAL_;
    if(active)return rate==hz?0:-EBUSY_;
    rate=hz;discard();return 0;
}
__attribute__((noinline,used)) int mic_set_channels(int pid,unsigned channels)
{
    if(!owner||pid!=owner)return -EBADF_;
    return !enabled||revoked?-EACCES_:channels==1?0:-EINVAL_;
}
__attribute__((noinline,used)) long mic_read(int pid,void *dst,unsigned bytes)
{
    if(!owner||pid!=owner)return -EBADF_;
    if(revoked||!enabled)return -EACCES_;
    if(error)return error;
    if(bytes&1u)return -EINVAL_;
    if(!bytes)return 0;
    if(!dst)return -EFAULT_;
    if(!active){
        int rc=mic_hw_start(rate,gain,lane);
        if(rc<0){error=rc;return rc;}
        active=1;
        return -EAGAIN_;
    }
    unsigned n=bytes/2u;
    if(n>count)n=count;
    if(!n)return -EAGAIN_;
    uint8_t *out=dst;
    for(unsigned i=0;i<n;++i){
        uint16_t x=(uint16_t)ring[head];
        ring[head]=0;
        head=(head+1)&(CAPTURE_RING-1u);
        out[2*i]=(uint8_t)x;out[2*i+1]=(uint8_t)(x>>8);
    }
    count-=n;
    return (long)(2u*n);
}
/* Called only while capture is active. Scheduler never starts an input
 * stream, and no voice samples are copied to a file, network or log. */
__attribute__((noinline,used)) void mic_poll(void)
{
    if(!active)return;
    struct proc *p=proc_by_pid(owner);
    if(!p||p->state==PROC_STOPPED||p->state==PROC_ZOMBIE||p->state==PROC_UNUSED||
       !tty_local_control(p)){
        revoked=1;stop_capture(-EACCES_);return;
    }
    int16_t block[MIC_BLOCK];
    int rc=mic_hw_poll(block);
    if(rc<0){stop_capture(rc);return;}
    if(!rc)return;
    unsigned overflow=rc==2;
    for(unsigned i=0;i<MIC_BLOCK;++i){
        int x=block[i];
        low+=(x*256-low)>>cut; /* DC removal, 50–80 Hz speech roll-off */
        if(settle){--settle;continue;}
        int y=x-(low>>8);
        if(y>32767)y=32767;
        if(y<-32768)y=-32768;
        if(count==CAPTURE_RING){
            ring[head]=0;
            head=(head+1)&(CAPTURE_RING-1u);
            --count;overflow=1;
        }
        ring[(head+count)&(CAPTURE_RING-1u)]=(int16_t)y;
        ++count;
    }
    if(overflow)++overruns;
    memset(block,0,sizeof block);
}
__attribute__((noinline,used)) void mic_close(int pid)
{
    if(!owner||pid!=owner)return;
    stop_capture(0);
    owner=revoked=0;
}
void mic_shutdown(void)
{
    enabled=0;revoked=1;stop_capture(0);
}
