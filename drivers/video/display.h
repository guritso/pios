#pragma once
#include <stdint.h>
#include "pios/layout.h"

/* Shared RGB565 surface of the resident. LCD writes and both capture paths
 * must see the same frame and orientation. No display registers here. */
static uint16_t *frame;
static unsigned rotation = 1;

static unsigned position(int x, int y)
{
    switch (rotation) {
    case 1: return x * WIDTH + WIDTH - 1 - y;
    case 2: return FRAME_BYTES / 2 - 1 - (y * WIDTH + x);
    case 3: return (HEIGHT - 1 - x) * WIDTH + y;
    default: return y * WIDTH + x;
    }
}
/* Common logical coordinate space for LCD, screenshots and VUI2 pixels. */
static inline void plot_pixel(int x, int y, uint16_t color)
{
    unsigned width = rotation % 2 ? HEIGHT : WIDTH;
    unsigned height = rotation % 2 ? WIDTH : HEIGHT;
    if ((unsigned)x < width && (unsigned)y < height)
        frame[position(x, y)] = color;
}
