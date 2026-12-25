/* One generic PCM descriptor, one backend selected at open.
 * A2DP connectivity cannot redirect a running application or fall
 * back to the speaker unexpectedly. */
#include <stdio.h>
#include "pios.h"
#include "pios/proc.h"
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#include "local_audio.h"
#include "a2dp_audio.h"

enum { ROUTE_NONE, ROUTE_LOCAL, ROUTE_BT };
static unsigned route;
static int route_pid, system_mute;

__attribute__((noinline,used)) int audio_open(int pid)
{
    if (pid<=0) return -EINVAL_;
    if (route || local_pcm_busy() || bt_pcm_busy()) return -EBUSY_;
    unsigned next=bt_audio_active()?ROUTE_BT:ROUTE_LOCAL;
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
__attribute__((noinline,used)) void audio_poll(void) { local_pcm_poll(); }
void audio_shutdown(void) { local_pcm_abort(); }
int audio_owned_by(int pid) { return route && pid>0 && route_pid==pid; }
__attribute__((noinline,used)) void audio_toggle_mute(void)
{
    system_mute=!system_mute;
    local_pcm_mute(system_mute);
    bt_pcm_mute(system_mute);
}
__attribute__((noinline,used)) unsigned audio_snapshot(char *out,unsigned cap)
{
    if(!out || !cap)return 0;
    int n=snprintf(out,cap,"route=%s selected=%s mute=%d\n",
        route==ROUTE_BT?"bluetooth":route==ROUTE_LOCAL?"speaker":
        local_pcm_busy()?"speaker-drain":bt_pcm_busy()?"bluetooth-drain":"none",
        bt_audio_active()?"bluetooth":"speaker",system_mute);
    if(n<0 || (unsigned)n>=cap)return n<0?0:cap-1;
    unsigned used=(unsigned)n;
    char status[MSG]={0};
    bt_audio_control(BT_OP_AUDIO_STATUS,0,status);
    n=snprintf(out+used,cap-used,"%s\n",status);
    if(n<0 || (unsigned)n>=cap-used)return n<0?used:cap-1;
    used+=(unsigned)n;
    return used+local_pcm_snapshot(out+used,cap-used);
}
