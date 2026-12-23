#pragma once

/* Physical RGB565 layout. Logical width is adjusted by the resident. */
enum { WIDTH = 128, HEIGHT = 160, FRAME_BYTES = WIDTH * HEIGHT * 2 };
enum { STAGE_SIZE = 256 * 1024 };
enum { PAGE_SIZE = 4096, USER_BASE = 0x00400000u, USER_SPAN = 0x00400000u };
