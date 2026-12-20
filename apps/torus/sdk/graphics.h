#pragma once
#include "sdk/screen.h"

/* VUI2 and VUIF: the VUI1 fields stay at the original offsets. The graphics image is
 * selected by magic before passing this structure; VUI1 callers never read
 * or supply its extension. frame_ms is a wrapping millisecond clock. */
struct screen_v2 {
    struct screen text;
    void (*pixel)(int x, int y, uint16_t rgb565);
    unsigned height;
    uint32_t frame_ms;
};

typedef int (*draw_screen_v2)(const struct screen_v2 *screen);

/* Zero draws a static frame. One requests the standard cadence. Two is
 * available only with VUIF magic: request another frame after the next BT/
 * input/Power service iteration, without a time cap. Other results fail.
 * VUIF uses this same struct but cannot be activated by a VUI2-only loader. */
enum { VUI2_STATIC = 0, VUI2_ANIMATE = 1, VUI2_ANIMATE_FAST = 2 };
