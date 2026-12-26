#pragma once
#include <stdint.h>
#define MIC_DEVICE "/dev/audioin0"
#define MICIO_GET    0x4120u
#define MICIO_ENABLE 0x4121u
#define MICIO_GAIN   0x4122u
#define MICIO_SET_LANE 0x4123u
#define MIC_RATE_DEFAULT 8000u
#define MIC_INFO_VERSION 1u
/* SYS_AUDIO_CONTROL: GET(arg1 pointer,arg2 sizeof), ENABLE/GAIN
 * (arg1 scalar,arg2=0). The kernel validates user pointers and local
 * origin for setters. No control operation opens a capture stream. */
struct pios_mic_info {
    uint32_t version, enabled, active, rate, gain, owner;
    int32_t error;
    uint32_t overruns;
};
#ifdef PIOS_AUDIO_DRIVER
int mic_control(unsigned op,unsigned arg,struct pios_mic_info *out);
int mic_open(int pid);
long mic_read(int pid,void *dst,unsigned bytes);
int mic_set_lane(int pid,unsigned lane);
int mic_set_rate(int pid,unsigned rate);
int mic_set_channels(int pid,unsigned channels);
void mic_close(int pid);
void mic_poll(void);
void mic_shutdown(void);
int mic_codec_busy(void);
#endif
