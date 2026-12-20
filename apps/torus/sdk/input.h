#pragma once
#include "screen.h"
#include "keys.h"

/* VUI1 exposes "Tecla <decimal code>" until release. Codes from the
 * physical matrix are bytes: single digits as well as ASCII values. */
static inline int screen_key(const struct screen *s)
{
    const char *p = s->key;
    const char *prefix = "Tecla ";
    while (*prefix)
        if (*p++ != *prefix++)
            return 0;
    unsigned key = 0;
    for (unsigned digits = 0; *p; ++p, ++digits) {
        if (digits == 3 || *p < '0' || *p > '9')
            return 0;
        key = key * 10 + (unsigned)(*p - '0');
    }
    return key <= 255 ? (int)key : 0;
}
