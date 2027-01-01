#include "pios.h"
#include "pios/proc.h"
#include "pios/service.h"
#include "drivers/audio/local_audio.h"
#include "sc6531e_fm.h"
#include "radio.h"

static int owner,tuned;
int radio_busy(void){ return owner!=0; }
int radio_open(int pid)
{
    if(platform!=VITA_BOARD) return -ENODEV_;
    /* Keep the clock snapshot valid until fm_survey_close restores it. */
    enum service_state bt=bluetooth_service.state();
    if(owner || (bt!=SERVICE_OFF && bt!=SERVICE_ON)) return -EBUSY_;
    struct fm_cal cal={0};
    if(fm_survey_open(&cal)) return -EIO_;
    owner=pid;
    tuned=0;
    return 0;
}
void radio_close(int pid)
{
    if(!owner || owner!=pid) return;
    local_fm_stop();
    fm_survey_close();
    owner=tuned=0;
}
int radio_command(int pid,unsigned op,unsigned arg,struct fm_sample *out)
{
    if(!owner || pid!=owner) return -EBADF_;
    if(op==RADIO_STATUS){
        int rc=fm_result(out);
        if(rc==2) return -EAGAIN_;
        if(rc<0) return rc==-3?-ETIMEDOUT_:-EIO_;
        tuned=!rc;
        return rc;
    }
    if(op!=RADIO_TUNE && op!=RADIO_SEEK_UP && op!=RADIO_SEEK_DOWN) return -EINVAL_;
    if(arg<87500 || arg>108000 || arg%100) return -EINVAL_;
    local_fm_stop();
    fm_mute(1);
    tuned=0;
    return fm_begin(arg,op==RADIO_TUNE?0:op==RADIO_SEEK_UP?1:-1)?-EIO_:0;
}
int radio_read(int pid,void *buf,unsigned size)
{
    if(pid!=owner || !owner) return -EBADF_;
    if(!tuned) return -EAGAIN_;
    if(size<RADIO_PERIOD*2) return -EINVAL_;
    int rc=local_fm_period(pid,buf,size);
    if(rc==-EAGAIN_) fm_mute(0);
    return rc;
}

int radio_stream_status(int pid,struct radio_stream *out)
{
    if(!owner || owner!=pid)return -EBADF_;
    local_fm_status(out);
    return 0;
}
