#include <stdint.h>
#include "pios.h"
#include "pios/storage.h"
#ifdef __arm__
#include "drivers/rtc/rtc.h"
#endif
#ifndef __arm__
#include <time.h>
#endif

/* FAT stores local civil time without a timezone. The bridge supplies
 * local wall seconds (Unix time plus its UTC offset) over the AEAD channel.
 * This is a legacy fallback; the retained RTC is authoritative on the Vita. */
#ifdef __arm__
static uint32_t wall, sample_ms;

int sync_wall(const char *input)
{
    uint32_t n = 0;
    while (*input) {
        unsigned digit = *input++ - '0';
        if (digit > 9 || n > (UINT32_MAX - digit) / 10)
            return 0;
        n = 10 * n + digit;
    }
    if (n < 315532800u)
        return 0;
    wall = n;
    sample_ms = uptime_ms;
    return 1;
}

#else
int sync_wall(const char *input) { (void)input; return 0; }
#endif

DWORD get_fattime(void)
{
#ifdef __arm__
    struct pios_calendar c;
    if (!rtc_read_calendar(&c))
        return ((DWORD)(c.year-1980)<<25) | ((DWORD)c.month<<21) | ((DWORD)c.day<<16) |
               ((DWORD)c.hour<<11) | ((DWORD)c.minute<<5) | (c.second/2);
    unsigned age = (uptime_ms - sample_ms) / 1000;
    if (!wall || age > 86400 || UINT32_MAX - wall < age)
        return 0;
    uint32_t now = wall + age;
    unsigned days = now / 86400;
    unsigned year = 1970;
    unsigned leap;
    for (;; year++) {
        leap = !(year % 4) && (year % 100 || !(year % 400));
        if (days < 365 + leap)
            break;
        days -= 365 + leap;
    }
    static const uint8_t lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned month = 0;
    for (; month < 12; month++) {
        unsigned length = lengths[month] + (month == 1 && leap);
        if (days < length)
            break;
        days -= length;
    }
    return ((year - 1980) << 25) | ((month + 1) << 21) | ((days + 1) << 16) |
           ((now / 3600 % 24) << 11) | ((now / 60 % 60) << 5) | ((now % 60) / 2);
#else
    time_t t = time(NULL);
    struct tm *local = localtime(&t);
    if (!local || local->tm_year < 80 || local->tm_year > 207)
        return 0;
    return ((DWORD)(local->tm_year - 80) << 25) | ((local->tm_mon + 1) << 21) |
           (local->tm_mday << 16) | (local->tm_hour << 11) | (local->tm_min << 5) |
           (local->tm_sec / 2);
#endif
}
