#pragma once
#include "pios/radio.h"
int radio_busy(void);
int radio_open(int pid);
void radio_close(int pid);
int radio_command(int pid,unsigned op,unsigned arg,struct fm_sample *out);
int radio_read(int pid,void *buf,unsigned size);
int radio_stream_status(int pid,struct radio_stream *out);
