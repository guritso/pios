#pragma once

/* Physical inactivity policy. The requested brightness (light) is distinct
 * from the effective backlight; never suspend the display or the scheduler. */
void display_idle_init(void);
void display_idle_tick(void);
int display_idle_inhibitor(void); /* Active focused PID or 0; no mutation. */
int display_idle_activity(void); /* 1 when this input must be consumed to wake */
void display_backlight_set(unsigned percent);
int display_backlight_pulse(unsigned percent, unsigned duration_ms);
int display_idle_control(unsigned op, unsigned dim_seconds, unsigned off_seconds);
