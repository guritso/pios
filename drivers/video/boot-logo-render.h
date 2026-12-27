#pragma once
#include <stdint.h>
#include "drivers/video/boot-logo.h"
/* Shared asset and RGB565 conversion for both the loader and kernel.
 * Values are <= 952; this reciprocal is exact in that range and avoids
 * the loader's ARMv5 software division dependency. */
static inline unsigned logo_div15(unsigned value)
{
    return (value*0x8889u)>>19;
}
static inline uint16_t pios_logo_pixel(unsigned x, unsigned y)
{
    if (x >= 60 || y >= 72) return 0;
    unsigned pair = logo_alpha[y][x / 2];
    unsigned a = x & 1 ? pair & 15 : pair >> 4;
    unsigned r = (y < 48 ? 6 : 31) * a;
    unsigned g = (y < 48 ? 55 : 63) * a;
    unsigned b = (y < 48 ? 25 : 31) * a;
    return (logo_div15(r+7)<<11)|(logo_div15(g+7)<<5)|logo_div15(b+7);
}
/* Inverse of the console's default rotation=1 physical_position().
 * Landscape 160x128, logical logo left=50, top=28; native 128x160. */
static inline uint16_t pios_logo_native(unsigned x, unsigned y)
{
    return pios_logo_pixel(y - 50, 127 - x - 28);
}
