#pragma once

void keylight_init(void);
int keylight_control(unsigned op, unsigned level);

void keylight_activity(int active); /* Physical keypad/power key only. */
