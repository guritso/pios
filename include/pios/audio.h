#pragma once
#define AUDIO_DEVICE "/dev/audio0"
#define AUDIO_STATS_CAP 2048u
#define AUDIO_RATE 8000u
#define AUDIOIO_SET_CHANNELS 0x4101u
#define AUDIOIO_SET_RATE 0x4103u

#ifdef PIOS_AUDIO_DRIVER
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
