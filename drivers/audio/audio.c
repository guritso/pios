/* One generic PCM descriptor, one backend selected at open.
 * A2DP connectivity cannot redirect a running application or fall
 * back to the speaker unexpectedly. */
#include <stdio.h>
#include <string.h>
#include "pios/storage.h"
#include "pios.h"
#include "pios/proc.h"
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#include "pios/mic.h"
#include "local_audio.h"
#include "a2dp_audio.h"

enum { ROUTE_NONE, ROUTE_LOCAL, ROUTE_BT };
static unsigned route;
static int route_pid, system_mute;
static unsigned volume=100;
unsigned audio_pcm_gain=32768;
static int policy_loaded;
static int policy_dirty;
static uint32_t policy_due;
static void apply_mute(int on)
{
    if(system_mute==on)return;
    system_mute=on;
    local_pcm_mute(on);
    bt_pcm_mute(on);
}
static void apply_volume(unsigned value)
{
    volume=value;
    audio_pcm_gain=(value*32768u+50u)/100u;
}
static int save_policy(unsigned gain,int mute)
{
    char text[32];
    int n=snprintf(text,sizeof text,"volume=%u\nmute=%d\n",gain,mute);
    return sd_write_audio_policy(text,(unsigned)n);
}
static void load_policy(void)
{
    if(policy_loaded)return;
    policy_loaded=1;
    char text[33];
    int n=sd_read_audio_policy(text,sizeof text-1);
    if(n<0){if(n!=-ENOENT_)klog("audio","policy",errno_text(n));return;}
    text[n]=0;
    /* Canonical, bounded decimal format; reject partial and trailing data. */
    if(strncmp(text,"volume=",7))goto invalid;
    const char *s=text+7;
    unsigned value=0,digits=0;
    while(*s>='0'&&*s<='9'&&digits<3){value=value*10u+(unsigned)(*s++-'0');digits++;}
    if(!digits||value>100||strncmp(s,"\nmute=",6))goto invalid;
    s+=6;
    if((s[0]!='0'&&s[0]!='1')||s[1]!='\n'||s[2])goto invalid;
    apply_volume(value);apply_mute(s[0]-'0');return;
invalid:
    klog("audio","policy","invalid; defaults");
}
int audio_control(unsigned op,unsigned value,unsigned reserved)
{
    if(reserved)return -EINVAL_;
    load_policy();
    switch(op){
    case AUDIO_CTL_VOLUME_GET:return value?-EINVAL_:(int)volume;
    case AUDIO_CTL_MUTE_GET:return value?-EINVAL_:system_mute;
    case AUDIO_CTL_OUTPUT_GET:return value?-EINVAL_:bt_audio_active()?AUDIO_OUTPUT_BLUETOOTH:AUDIO_OUTPUT_SPEAKER;
    case AUDIO_CTL_ROUTE_GET:
        if(value)return -EINVAL_;
        return route?route:local_pcm_busy()?ROUTE_LOCAL:bt_pcm_busy()?ROUTE_BT:ROUTE_NONE;
    case AUDIO_CTL_VOLUME_SET:
    case AUDIO_CTL_MUTE_SET:{
        if(value>(op==AUDIO_CTL_VOLUME_SET?100u:1u))return -EINVAL_;
        unsigned next_volume=op==AUDIO_CTL_VOLUME_SET?value:volume;
        int next_mute=op==AUDIO_CTL_MUTE_SET?(int)value:system_mute;
        if(next_volume==volume && next_mute==system_mute && !policy_dirty)return 0;
        int rc=save_policy(next_volume,next_mute);
        if(rc<0)return rc;
        policy_dirty=0;
        apply_volume(next_volume);apply_mute(next_mute);
        return 0;
    }
    default:return -EINVAL_;
    }
}

__attribute__((noinline,used)) int audio_open(int pid)
{
    if (pid<=0) return -EINVAL_;
    load_policy();
    if (route || local_pcm_busy() || bt_pcm_busy()) return -EBUSY_;
    unsigned next=bt_audio_active()?ROUTE_BT:ROUTE_LOCAL;
    if(next==ROUTE_LOCAL && mic_codec_busy())return -EBUSY_;
    int rc=next==ROUTE_BT?bt_pcm_open(pid):local_pcm_open(pid,system_mute);
    if(rc<0) return rc;
    route=next;
    route_pid=pid;
    return 0;
}
__attribute__((noinline,used)) void audio_close(void)
{
    if(route==ROUTE_LOCAL) local_pcm_close();
    else if(route==ROUTE_BT) bt_pcm_close();
    route=ROUTE_NONE;
    route_pid=0;
}
__attribute__((noinline,used)) long audio_write(const void *pcm, unsigned bytes)
{
    return route==ROUTE_LOCAL?local_pcm_write(pcm,bytes):
           route==ROUTE_BT?bt_pcm_write(pcm,bytes):-EBADF_;
}
__attribute__((noinline,used)) int audio_set_channels(int pid,unsigned channels)
{
    return route==ROUTE_LOCAL?local_pcm_set_channels(pid,channels):
           route==ROUTE_BT?bt_pcm_set_channels(pid,channels):-EBADF_;
}
__attribute__((noinline,used)) int audio_set_rate(int pid,unsigned rate)
{
    return route==ROUTE_LOCAL?local_pcm_set_rate(pid,rate):
           route==ROUTE_BT?bt_pcm_set_rate(pid,rate):-EBADF_;
}
__attribute__((noinline,used)) void audio_poll(void)
{
    local_pcm_poll();
    if(policy_dirty && (int32_t)(uptime_ms-policy_due)>=0){
        int rc=save_policy(volume,system_mute);
        if(rc==-EBUSY_){policy_due=uptime_ms+500;return;}
        policy_dirty=0;
        if(rc<0)klog("audio","policy",errno_text(rc));
    }
}
void audio_shutdown(void) { local_pcm_abort(); }
int audio_owned_by(int pid) { return route && pid>0 && route_pid==pid; }
__attribute__((noinline,used)) void audio_toggle_mute(void)
{
    load_policy();
    apply_mute(!system_mute);
    policy_dirty=1;policy_due=uptime_ms+500;
}
__attribute__((noinline,used)) unsigned audio_snapshot(char *out,unsigned cap)
{
    if(!out || !cap)return 0;
    load_policy();
    int n=snprintf(out,cap,"route=%s selected=%s mute=%d volume=%u\n",
        route==ROUTE_BT?"bluetooth":route==ROUTE_LOCAL?"speaker":
        local_pcm_busy()?"speaker-drain":bt_pcm_busy()?"bluetooth-drain":"none",
        bt_audio_active()?"bluetooth":"speaker",system_mute,volume);
    if(n<0 || (unsigned)n>=cap)return n<0?0:cap-1;
    unsigned used=(unsigned)n;
    char status[MSG]={0};
    bt_audio_control(BT_OP_AUDIO_STATUS,0,status);
    n=snprintf(out+used,cap-used,"%s\n",status);
    if(n<0 || (unsigned)n>=cap-used)return n<0?used:cap-1;
    used+=(unsigned)n;
    return used+local_pcm_snapshot(out+used,cap-used);
}
