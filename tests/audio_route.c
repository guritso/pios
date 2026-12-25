/* The public dispatcher with explicitly mocked backends. Numeric control
 * sentinels stay in memory; this test neither plays nor creates audio. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "drivers/audio/audio.c"

static int local_owner, local_drain, local_error, local_writes, local_muted;
static int bt_owner, bt_drain, bt_requested, bt_ready, bt_writes, bt_muted;
int local_pcm_busy(void){return local_owner || local_drain;}
int local_pcm_open(int pid,int mute){
    assert(!local_owner && !local_drain && mute==local_muted);
    if(local_error)return local_error;
    local_owner=pid;return 0;
}
void local_pcm_close(void){assert(local_owner);local_owner=0;local_drain=1;}
void local_pcm_abort(void){local_owner=local_drain=0;}
void local_pcm_poll(void){local_drain=0;}
void local_pcm_mute(int on){local_muted=on;if(on)local_drain=0;}
long local_pcm_write(const void *pcm,unsigned bytes){assert(local_owner && pcm);++local_writes;return bytes;}
int local_pcm_set_rate(int pid,unsigned rate){return pid!=local_owner?-EBADF_:rate==8000?0:-EINVAL_;}
int local_pcm_set_channels(int pid,unsigned channels){return pid!=local_owner?-EBADF_:channels==1?0:-EINVAL_;}
unsigned local_pcm_snapshot(char *out,unsigned cap){return snprintf(out,cap,"speaker\n");}
int bt_pcm_busy(void){return bt_owner || bt_drain;}
int bt_audio_active(void){return bt_requested;}
int bt_pcm_open(int pid){if(!bt_ready)return -ENODEV_;assert(!bt_owner&&!bt_drain);bt_owner=pid;return 0;}
void bt_pcm_close(void){assert(bt_owner);bt_owner=0;bt_drain=1;}
void bt_pcm_mute(int on){bt_muted=on;if(on)bt_drain=0;}
long bt_pcm_write(const void *pcm,unsigned bytes){
    assert(bt_owner && pcm);++bt_writes;
    return bt_ready?(long)bytes:-ENETDOWN_;
}
int bt_pcm_set_rate(int pid,unsigned rate){return pid!=bt_owner?-EBADF_:rate==8000?0:-EINVAL_;}
int bt_pcm_set_channels(int pid,unsigned channels){return pid!=bt_owner?-EBADF_:channels==1?0:-EINVAL_;}
int bt_audio_control(unsigned op,int available,char *out){
    (void)available;assert(op==BT_OP_AUDIO_STATUS);strcpy(out,"bluetooth");return 0;
}
int main(void)
{
    uint16_t sentinel=0;
    char out[AUDIO_STATS_CAP];
    assert(audio_open(0)==-EINVAL_ && audio_write(&sentinel,2)==-EBADF_);
    local_error=-EIO_;
    assert(audio_open(7)==-EIO_ && !route);
    bt_requested=1;
    assert(audio_open(7)==-ENODEV_ && !route && !local_owner);
    bt_ready=1;
    /* Local PMU failure cannot disable already working Bluetooth. */
    assert(!audio_open(7) && route==ROUTE_BT && audio_owned_by(7));
    assert(audio_open(8)==-EBUSY_ && !audio_owned_by(8));
    assert(audio_write(&sentinel,2)==2 && bt_writes==1 && !local_writes);
    assert(audio_set_rate(8,8000)==-EBADF_ && audio_set_rate(7,8000)==0);
    assert(audio_set_channels(7,1)==0);
    bt_ready=bt_requested=0;
    assert(audio_write(&sentinel,2)==-ENETDOWN_ && !local_writes);
    audio_toggle_mute();
    assert(local_muted && bt_muted);
    audio_close();assert(!route && !audio_owned_by(7));
    assert(audio_open(8)==-EBUSY_);
    bt_drain=0;local_error=0;
    assert(!audio_open(8) && route==ROUTE_LOCAL && local_owner==8);
    assert(audio_set_channels(7,1)==-EBADF_ && audio_set_channels(8,1)==0);
    bt_ready=bt_requested=1;
    assert(audio_write(&sentinel,2)==2 && local_writes==1 && bt_writes==2);
    audio_toggle_mute();assert(!local_muted && !bt_muted);
    audio_snapshot(out,sizeof out);assert(strstr(out,"route=speaker selected=bluetooth mute=0"));
    audio_close();assert(audio_open(9)==-EBUSY_ && local_drain);
    audio_poll();assert(!local_drain && !audio_open(9) && route==ROUTE_BT);
    audio_close();bt_drain=0;bt_ready=bt_requested=0;
    assert(!audio_open(10) && route==ROUTE_LOCAL);
    audio_shutdown();assert(!local_pcm_busy());
    puts("PASS common PCM ABI: exclusive route, failure isolation, pending BT no fallback, sticky owner, drain, system mute, shutdown");
    return 0;
}
