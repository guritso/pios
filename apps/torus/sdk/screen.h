#pragma once
#include <stdint.h>

/* VUI1 ABI. The resident runtime owns the display, input and USB session.
 * Each call draws one frame and returns zero on success. */
struct screen {
    void (*line)(int y, const char *text, uint16_t color);
    int (*format)(char *out, const char *format, ...);
    const char *key;
    const char *status;
    unsigned uptime;
    unsigned initial_heap;
    unsigned width;
};

/* VUI1's line renderer shows at most 19 characters. A new resident may
 * append "|K<major>.<minor>.<patch>" past those columns. Old bases provide
 * only plain text, and old UIs still display the same visible prefix. */
enum { STATUS_COLUMNS = 19, RELEASE_TEXT = 12 };
typedef int (*draw_screen)(const struct screen *screen);
