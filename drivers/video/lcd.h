#pragma once
#include <stdint.h>
#include <string.h>
#include "syscode.h"

/* Private single display of the resident image. The handset rotates the
 * logical view, but the hardware and both transports use physical pixels. */
#include "drivers/video/display.h"
static uint16_t previous_frame[WIDTH * HEIGHT];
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

__attribute__((noinline)) static void present(void)
{
    if (!previous_valid || memcmp(frame, previous_frame, FRAME_BYTES)) {
        vita_update_rows(frame, previous_valid ? previous_frame : NULL);
        memcpy(previous_frame, frame, FRAME_BYTES);
        previous_valid = 1;
    }
}
