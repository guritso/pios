#pragma once
#include <stdint.h>
#define MIC_BLOCK 160u
int mic_hw_available(void);
int mic_hw_start(unsigned rate,unsigned gain,unsigned lane);
int mic_hw_poll(int16_t out[MIC_BLOCK]);
int mic_hw_stop(void);
int mic_hw_gain(unsigned gain);
int mic_hw_faulted(void);
