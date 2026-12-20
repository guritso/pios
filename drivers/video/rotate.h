#pragma once
#include <stdint.h>

/* Rotate a little-endian RGB565 landscape surface clockwise. Walk eight
 * source rows at once so the destination writes are contiguous. The user
 * buffer has no alignment requirement. */
static inline void rotate_rgb565(uint16_t *dst, const uint8_t *src,
                                 void (*checkpoint)(void))
{
    _Static_assert(FB_HEIGHT % 8 == 0, "rotation requires complete strips");
    for (unsigned y = 0; y < FB_HEIGHT; y += 8) {
        checkpoint();
        for (unsigned x = 0; x < FB_WIDTH; ++x) {
            uint16_t *out = dst + x * FB_HEIGHT + FB_HEIGHT - y - 8;
            const uint8_t *in = src + 2 * (y * FB_WIDTH + x);
            for (unsigned i = 0; i < 8; ++i) {
                const uint8_t *p = in + 2 * FB_WIDTH * i;
                out[7 - i] = p[0] | (p[1] << 8);
            }
        }
    }
}
