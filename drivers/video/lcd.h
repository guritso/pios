#pragma once
#include <stdint.h>
#include <string.h>
#include "syscode.h"

/* Private single display of the resident image. The handset rotates the
 * logical view, but the hardware and both transports use physical pixels. */
#include "drivers/video/display.h"
#include "drivers/video/scanout.h"
static struct scanout lcd;
static uint16_t pixels[WIDTH * HEIGHT] __attribute__((aligned(32)));
static uint16_t scan_pixels[WIDTH * HEIGHT] __attribute__((aligned(32)));
static uint16_t *back = pixels, *previous_frame = scan_pixels;
/* Full writes replace back. Only a redraw without a write needs to
 * recover the base after handing it to the controller. */
static int base_on_front;
static void restore_base(void)
{
    if (base_on_front) {
        memcpy(back, previous_frame, FRAME_BYTES);
        base_on_front = 0;
    }
}
static int previous_valid;
#include "drivers/video/font.h"

enum { CELL_W = 6, CELL_H = 12, COLS = HEIGHT / CELL_W, ROWS = WIDTH / CELL_H - 2 };

__attribute__((noinline, used)) static void line_at(int x, int y, const char *text, uint16_t color)
{
    if (!*text) return;
    // Precompute RGB565 intensities for this line against the black LCD background.
    uint16_t palette[16];
    for (unsigned i=0;i<16;i++) {
        unsigned r = ((color >> 11) * i + 7) / 15;
        unsigned g = (((color >> 5) & 63) * i + 7) / 15;
        unsigned b = ((color & 31) * i + 7) / 15;
        palette[i] = (r << 11) | (g << 5) | b;
    }
    for (; *text && x + CELL_W <= HEIGHT; x += CELL_W, ++text) {
        unsigned ch = (unsigned char)*text;
        const uint8_t *glyph = glyphs[(ch >= 32 && ch <= 126 ? ch : '?') - 32];
        for (int row=0;row<CELL_H;row++)
            for (int col=0;col<CELL_W;col+=2) {
                uint8_t pair = *glyph++;
                frame[position(x+col,y+row)] = palette[pair >> 4];
                frame[position(x+col+1,y+row)] = palette[pair & 15];
            }
    }
}

#include "drivers/video/hud.h"

static uint16_t last_plane_pixels[HUD_W * HUD_H];
static struct vita_plane last_plane;

/* Unicorn emulates the display bus at this boundary, not the compositor. */
__attribute__((noinline, used))
static void lcd_submit(const uint16_t *next, const uint16_t *previous,
                       const struct vita_plane *plane, const struct vita_plane *old_plane)
{
    vita_update_rows(next, previous, plane, old_plane, board_io_checkpoint);
}

static int scene_changed(const struct vita_plane *plane)
{
    if (!previous_valid || !plane->pixels)
        return 1;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        const uint16_t *cur = frame + y * WIDTH, *old = previous_frame + y * WIDTH;
        if (y < plane->y || y - plane->y >= plane->h) {
            if (memcmp(cur, old, WIDTH * sizeof *cur)) return 1;
        } else if (memcmp(cur, old, plane->x * sizeof *cur) ||
            memcmp(cur + plane->x + plane->w, old + plane->x + plane->w,
                   (WIDTH - plane->x - plane->w) * sizeof *cur)) return 1;
    }
    return 0;
}

static void present(void)
{
    int source = !previous_valid || memcmp(frame, previous_frame, FRAME_BYTES);
    int scene = source && scene_changed(&hud_plane);
    const struct vita_plane *plane = hud_plane.pixels ? &hud_plane : NULL;
    const struct vita_plane *old = last_plane.pixels ? &last_plane : NULL;
    int overlay = !!plane != !!old ||
        (plane && old && (plane->x != old->x || plane->y != old->y ||
                         plane->w != old->w || plane->h != old->h ||
                         memcmp(plane->pixels, old->pixels, sizeof last_plane_pixels)));
    if (platform == VITA_BOARD && lcd.state == LCD_IDLE &&
        !sys_data.spi && !(sys_data.mac & 0x100)) {
        if (!scene && !overlay) return;
        if (!plane) {
            /* refresh has retired the prior transfer. Hand the completed
             * drawing surface to LCDC and recycle only the retired one. */
            back = previous_frame;
            previous_frame = frame;
            frame = back;
            base_on_front = 1;
        } else {
            /* Keep the original scene for removing the software HUD. */
            memcpy(previous_frame, frame, FRAME_BYTES);
            for (unsigned y = 0; y < plane->h; y++)
                memcpy(previous_frame + (plane->y + y) * WIDTH + plane->x,
                       plane->pixels + y * plane->w, plane->w * sizeof(uint16_t));
        }
        previous_valid = 1;
        scanout_start(&lcd, previous_frame);
        if (scene && hud_owner) hud_presented();
    } else {
        if (scene || overlay) {
            lcd_submit(frame, previous_valid ? previous_frame : NULL, plane, old);
            if (scene && hud_owner) hud_presented();
        }
        if (source) {
            memcpy(previous_frame, frame, FRAME_BYTES);
            previous_valid = 1;
        }
    }
    if (overlay) {
        if (plane) {
            last_plane = *plane;
            memcpy(last_plane_pixels, plane->pixels, sizeof last_plane_pixels);
            last_plane.pixels = last_plane_pixels;
        } else last_plane.pixels = NULL;
    }
}

__attribute__((noinline, used)) int display_capture(uint8_t *out)
{
    if (!previous_valid) return -EAGAIN_;
    if ((rotation & 1u) == 0) return -ENODEV_;
    /* The compositor runs on this same kernel thread. While this syscall
     * copies the previous submission, neither base nor HUD can be changed. */
    for (int y = 0; y < FB_HEIGHT; ++y)
        for (int x = 0; x < FB_WIDTH; ++x) {
            unsigned i = position(x, y);
            unsigned px = (i % WIDTH) - last_plane.x;
            unsigned py = (i / WIDTH) - last_plane.y;
            uint16_t rgb = last_plane.pixels && px < last_plane.w && py < last_plane.h
                ? last_plane.pixels[py * last_plane.w + px] : previous_frame[i];
            *out++ = rgb & 255;
            *out++ = rgb >> 8;
        }
    return 0;
}
