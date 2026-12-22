#pragma once
#include "sdk/graphics.h"

enum { TORUS_DRAW_RATE = -2, TORUS_LCD_WARMUP = -1 };

#ifdef TORUS_PACKAGE
int draw(const struct screen_v2 *screen, int lcd_fps);
#else
int draw(const struct screen_v2 *screen);
#endif
