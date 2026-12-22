#pragma once
#include "pios/clock.h"
int rtc_read_calendar(struct pios_calendar *out);
int rtc_begin_set(const struct pios_calendar *calendar);
int rtc_poll_set(unsigned ticket);
