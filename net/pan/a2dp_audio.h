#pragma once
#include <stdint.h>
int bt_audio_init(void);
int bt_audio_active(void);
int bt_audio_control(unsigned op, int available, char *out);
void bt_audio_poll(const uint8_t *peer, int available, uint32_t now);
