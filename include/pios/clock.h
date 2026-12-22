#pragma once
#include <stdint.h>

/* SYS_CLOCK(op, pointer/token, size). Local civil time, not UTC or uptime.
 * READ fills the fixed ABI below. SET starts an asynchronous counter update
 * and returns a positive ticket. POLL(ticket, 0) returns 0, -EAGAIN or error. */
enum { PIOS_CLOCK_READ = 0, PIOS_CLOCK_SET = 1, PIOS_CLOCK_POLL = 2 };
struct pios_calendar {
    uint16_t year;
    uint8_t month, day, hour, minute, second, reserved;
};
