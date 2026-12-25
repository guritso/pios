#pragma once
int vibrator_control(unsigned op,unsigned value,unsigned reserved);
void vibrator_init(void);
void vibrator_tick(void);
void vibrator_shutdown(void);
