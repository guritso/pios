/* Included in console.c to share its physical surface and LCD presenter. */
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"
#include "pios/proc.h"

int fb_owner;
static int pending_frame;

int fb_open(int pid)
{
    if (fb_owner) return -EBUSY_;
    fb_owner = pid;
    memset(pixels, 0, sizeof pixels);
    pending_frame = 1;
    return 0;
}

void fb_close(void)
{
    fb_owner = 0;
    dirty = 1;
}

int fb_write(const void *buf, unsigned len)
{
    if (!len) return 0;
    if (len != FB_BYTES) return -EINVAL_;
    const uint8_t *src = buf;
    for (int y = 0; y < FB_HEIGHT; ++y)
        for (int x = 0; x < FB_WIDTH; ++x, src += 2)
            pixels[position(x, y)] = src[0] | (src[1] << 8);
    pending_frame = 1;
    return len;
}
