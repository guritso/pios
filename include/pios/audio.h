#pragma once
#include <stdint.h>
#define AUDIO_DEVICE "/dev/audio0"
#define AUDIO_STATS_CAP 2048u
#define AUDIO_RATE 8000u
#define AUDIOIO_SET_CHANNELS 0x4101u
#define AUDIOIO_SET_RATE 0x4103u

/* SYS_AUDIO_CONTROL operations. No PCM descriptor is opened. */
enum { AUDIO_CTL_VOLUME_GET=0x4110, AUDIO_CTL_VOLUME_SET, AUDIO_CTL_MUTE_GET,
       AUDIO_CTL_MUTE_SET, AUDIO_CTL_OUTPUT_GET, AUDIO_CTL_ROUTE_GET };
enum { AUDIO_OUTPUT_SPEAKER, AUDIO_OUTPUT_BLUETOOTH };
enum { AUDIO_ROUTE_NONE, AUDIO_ROUTE_SPEAKER, AUDIO_ROUTE_BLUETOOTH };
#ifdef PIOS_AUDIO_DRIVER
/* Linear fixed-point user gain. The local hardware's existing /4 safety
 * attenuator remains independent; 100% equals the previous output. */
extern unsigned audio_pcm_gain;
static inline int16_t audio_scale_pcm(int16_t sample,unsigned gain)
{
    int32_t product=(int32_t)sample*(int32_t)gain;
    return gain==32768u?sample:(int16_t)(product<0?-((-product)>>15):product>>15);
}
int audio_control(unsigned op,unsigned value,unsigned reserved);
int audio_open(int pid);
void audio_close(void);
long audio_write(const void *pcm, unsigned bytes);
int audio_set_rate(int pid, unsigned rate);
int audio_set_channels(int pid, unsigned channels);
void audio_boot_pmu_init(void);
void audio_poll(void);
void audio_shutdown(void);
int audio_owned_by(int pid);
void audio_toggle_mute(void);
unsigned audio_snapshot(char *out, unsigned cap);
#endif
