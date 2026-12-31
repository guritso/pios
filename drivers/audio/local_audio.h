#pragma once
#include <stdint.h>
int local_pcm_open(int pid, int mute);
int local_pcm_set_rate(int pid, unsigned rate);
int local_pcm_set_channels(int pid, unsigned channels);
long local_pcm_write(const void *pcm, unsigned bytes);
void local_pcm_close(void);
void local_pcm_abort(void);
void local_pcm_mute(int on);
int local_pcm_busy(void);
void local_pcm_poll(void);
unsigned local_pcm_snapshot(char *out, unsigned cap);
struct radio_stream;
int local_fm_period(int pid,void *out,unsigned bytes);
void local_fm_status(struct radio_stream *out);
void local_fm_stop(void);
