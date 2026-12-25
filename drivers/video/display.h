#pragma once
#include <stdint.h>
#include "pios/layout.h"
#include "drivers/video/geometry.h"

/* Shared RGB565 surface of the resident. LCD writes and both capture paths
 * must see the same frame and orientation. No display registers here. */
static uint16_t *frame;
static unsigned rotation = 1;

static inline unsigned physical_position(unsigned r,int x,int y)
{
    switch (r) {
    case 1: return x * WIDTH + WIDTH - 1 - y;
    case 2: return FRAME_BYTES / 2 - 1 - (y * WIDTH + x);
    case 3: return (HEIGHT - 1 - x) * WIDTH + y;
    default: return y * WIDTH + x;
    }
}
static inline unsigned position(int x,int y) { return physical_position(rotation,x,y); }
static inline unsigned output_width(void) { return DISPLAY_GEOMETRY_WIDTH(geometry_for_rotation(rotation)); }
static inline unsigned output_height(void) { return DISPLAY_GEOMETRY_HEIGHT(geometry_for_rotation(rotation)); }
/* Common logical coordinate space for LCD, screenshots and VUI2 pixels. */
static inline void plot_pixel(int x, int y, uint16_t color)
{
    unsigned width = output_width(), height = output_height();
    if ((unsigned)x < width && (unsigned)y < height)
        frame[position(x, y)] = color;
}
