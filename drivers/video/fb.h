/* Included in console.c to share its physical surface and LCD presenter. */
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"
#include "pios/proc.h"

#include "drivers/video/rotate.h"

int fb_owner;
static int pending_frame;
static int fb_has_frame;
static int immediate_frame;

int fb_writable(void) { return !pending_frame; }

static void fb_consume_pending(void)
{
    if (!pending_frame) return;
    pending_frame = 0;
    proc_fb_wake(fb_owner);
}

void fb_set_immediate(int enabled)
{
    immediate_frame = enabled;
    if (enabled && pending_frame && lcd.state != LCD_ACTIVE)
        tasks[TASK_LCD].next = uptime_ms;
}

int fb_open(int pid)
{
    if (fb_owner) return -EBUSY_;
    fb_owner = pid;
    fb_has_frame = 0;
    immediate_frame = 0;
    base_on_front = 0;
    memset(back, 0, FRAME_BYTES);
    pending_frame = 1;
    return 0;
}

void fb_close(void)
{
    fb_owner = 0;
    fb_has_frame = 0;
    immediate_frame = 0;
    dirty = 1;
}

int fb_write(const void *buf, unsigned len)
{
    if (!len) return 0;
    if (len != FB_BYTES) return -EINVAL_;
    base_on_front = 0;
    const uint8_t *src = buf;
    if (rotation == 1) {
        rotate_rgb565(back, src, board_io_checkpoint);
    } else for (int y = 0; y < FB_HEIGHT; ++y) {
        if (!(y & 15)) board_io_checkpoint();
        for (int x = 0; x < FB_WIDTH; ++x, src += 2)
            back[position(x, y)] = src[0] | (src[1] << 8);
    }
    fb_has_frame = 1;
    pending_frame = 1;
    if (immediate_frame && lcd.state != LCD_ACTIVE)
        tasks[TASK_LCD].next = uptime_ms;
    return len;
}
