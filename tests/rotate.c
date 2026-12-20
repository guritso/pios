#include <assert.h>
#include "pios/layout.h"
#include "pios/display.h"
#include "drivers/video/rotate.h"

static unsigned calls;
static void checkpoint(void) { calls++; }

int main(void)
{
    static uint8_t buffer[FB_BYTES + 4];
    static uint16_t output[WIDTH * HEIGHT + 2];
    for (unsigned off = 0; off < 4; off++) {
        uint8_t *src = buffer + off;
        for (unsigned i = 0; i < FB_BYTES / 2; ++i) {
            src[2*i] = i;
            src[2*i+1] = i >> 8;
        }
        calls = 0;
        output[0] = output[WIDTH * HEIGHT + 1] = 0xffff;
        rotate_rgb565(output + 1, src, checkpoint);
        assert(calls == FB_HEIGHT / 8);
        for (unsigned y = 0; y < FB_HEIGHT; ++y)
            for (unsigned x = 0; x < FB_WIDTH; ++x)
                assert(output[1 + x*WIDTH + WIDTH-1-y] == y*FB_WIDTH + x);
        assert(output[0] == 0xffff && output[WIDTH * HEIGHT + 1] == 0xffff);
    }
}
