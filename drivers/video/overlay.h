/* Independent small layer; included by the framebuffer compositor. */
#pragma once
#define PIOS_OVERLAY_DRIVER
#include "pios/overlay.h"

_Static_assert(sizeof(struct pios_overlay_frame) == PIOS_OVERLAY_HEADER_BYTES, "overlay ABI size");

static uint16_t overlay_pixels[PIOS_OVERLAY_MAX_PIXELS];
static struct vita_plane app_overlay;
static int overlay_owner, overlay_pending, overlay_visible;

static void overlay_request(void)
{
    overlay_pending = 1;
    tasks[TASK_LCD].next = uptime_ms;
}

int overlay_get_owner(void)
{
    return overlay_owner;
}

__attribute__((noinline, used)) int overlay_open(int pid)
{
    if (overlay_owner) return -EBUSY_;
    overlay_owner = pid;
    return 0;
}

__attribute__((noinline, used)) void overlay_close(void)
{
    overlay_owner = 0;
    app_overlay.pixels = NULL;
    overlay_request();
}

static unsigned overlay_le16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

__attribute__((noinline, used)) int overlay_write(const void *buf, unsigned len)
{
    if (!len) return 0;
    if (len < PIOS_OVERLAY_HEADER_BYTES) return -EINVAL_;
    const uint8_t *p = buf;
    if (overlay_le16(p) != PIOS_OVERLAY_VERSION ||
        overlay_le16(p + 2) != PIOS_OVERLAY_RGB565 ||
        overlay_le16(p + 12) || overlay_le16(p + 14))
        return -EINVAL_;

    unsigned x = overlay_le16(p + 4), y = overlay_le16(p + 6);
    unsigned w = overlay_le16(p + 8), h = overlay_le16(p + 10);
    if (!x && !y && !w && !h && len == PIOS_OVERLAY_HEADER_BYTES) {
        app_overlay.pixels = NULL;
        overlay_request();
        return len;
    }
    if (!w || !h || x >= FB_WIDTH || y >= FB_HEIGHT ||
        w > FB_WIDTH - x || h > FB_HEIGHT - y ||
        w * h > PIOS_OVERLAY_MAX_PIXELS ||
        len != PIOS_OVERLAY_HEADER_BYTES + 2 * w * h)
        return -EINVAL_;
    if (!(rotation & 1)) return -ENODEV_;

    unsigned a = position(x, y), b = position(x + w - 1, y + h - 1);
    unsigned ax = a % WIDTH, ay = a / WIDTH, bx = b % WIDTH, by = b / WIDTH;
    unsigned left = ax < bx ? ax : bx, top = ay < by ? ay : by;
    /* The FD syscall validates the entire readable user range first. The
     * scheduler is the only consumer, so an invalid write cannot publish a
     * partial image and a valid one is visible at most once as a whole. */
    p += PIOS_OVERLAY_HEADER_BYTES;
    for (unsigned row = 0; row < h; row++) {
        if (!(row & 7)) board_io_checkpoint();
        for (unsigned col = 0; col < w; col++, p += 2) {
            unsigned at = position(x + col, y + row);
            overlay_pixels[(at / WIDTH - top) * h + at % WIDTH - left] = overlay_le16(p);
        }
    }
    app_overlay = (struct vita_plane){overlay_pixels, left, top, h, w};
    overlay_request();
    return len;
}

/* Stopped owners keep their descriptor, not the visible layer. No task
 * wake hook is required: the display task notices suspend/resume itself. */
static int overlay_tick(int paused)
{
    int show = app_overlay.pixels && !paused;
    int changed = show != overlay_visible || (show && overlay_pending);
    overlay_visible = show;
    overlay_pending = 0;
    return changed;
}
