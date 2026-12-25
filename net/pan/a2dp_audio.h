#pragma once
#include <stdint.h>
int bt_audio_init(void);
int bt_audio_active(void);
int bt_audio_control(unsigned op, int available, char *out);
void bt_audio_poll(const uint8_t *peer, int available, uint32_t now);

/* Private PCM backend; public applications use /dev/audio0. */
int bt_pcm_open(int pid);
void bt_pcm_close(void);
int bt_pcm_set_rate(int pid,unsigned rate);
int bt_pcm_set_channels(int pid,unsigned channels);
long bt_pcm_write(const void *pcm,unsigned bytes);
int bt_pcm_busy(void);
void bt_pcm_mute(int on);
