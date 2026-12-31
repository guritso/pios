#pragma once
#include <stdint.h>

/* Exclusive access, BT and audio off. Volatile receiver trims only. */
#include "../../include/pios/radio.h"
int fm_begin(unsigned khz,int direction);
int fm_result(struct fm_sample *s);
void fm_mute(int mute);
struct fm_cal { int rc, reference, final; uint8_t curve[64]; uint16_t dc[5]; unsigned iq; };
int fm_survey_open(struct fm_cal *cal);
int fm_measure(unsigned khz, struct fm_sample *sample);
int fm_seek(unsigned khz, int up, struct fm_sample *sample);
void fm_survey_close(void);
