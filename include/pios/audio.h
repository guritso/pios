#pragma once
#define AUDIO_DEVICE "/dev/audio0"
#define AUDIO_RATE 8000u
#define AUDIOIO_SET_CHANNELS 0x4101u
#define AUDIOIO_SET_RATE 0x4103u

#ifdef PIOS_AUDIO_DRIVER
int audio_open(int pid);
void audio_close(void);
long audio_write(const void *pcm, unsigned bytes);
int audio_set_rate(int pid, unsigned rate);
int audio_set_channels(int pid, unsigned channels);
#endif
