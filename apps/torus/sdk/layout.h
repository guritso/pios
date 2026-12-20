#pragma once

/* Physical RGB565 layout. Logical width is adjusted by the resident. */
enum { WIDTH = 128, HEIGHT = 160, FRAME_BYTES = WIDTH * HEIGHT * 2 };
enum { STAGE_SIZE = 256 * 1024 };
