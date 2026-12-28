#pragma once

/* /proc/battery is a read-only text snapshot, not a fuel gauge. */
enum { BATTERY_TEXT_CAP = 448 };
unsigned battery_snapshot(char out[BATTERY_TEXT_CAP]);

#include <stdint.h>
enum { BAT_GET, BAT_CALIBRATE, BAT_FACTORY };
enum { BAT_IDLE, BAT_SAMPLING, BAT_SAVED, BAT_UNSTABLE, BAT_UNPLUG, BAT_RANGE, BAT_STORAGE };
struct battery_info {
    unsigned full_mv, custom, state, remaining;
    int minutes;
    unsigned count;
    uint16_t history[16]; /* millivolts, oldest first */
};
int battery_flash_ok(void);
void battery_tick(void);
int battery_control(unsigned op, struct battery_info *out);
