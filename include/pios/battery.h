#pragma once

/* /proc/battery is a read-only text snapshot, not a fuel gauge. */
enum { BATTERY_TEXT_CAP = 448 };
unsigned battery_snapshot(char out[BATTERY_TEXT_CAP]);
