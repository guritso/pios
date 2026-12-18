#pragma once
#include <stdint.h>

enum { FB_WIDTH = 160, FB_HEIGHT = 128, FB_BYTES = FB_WIDTH * FB_HEIGHT * 2 };
#ifdef PIOS_DISPLAY_DRIVER
extern int fb_owner;
int fb_open(int pid);
void fb_close(void);
int fb_write(const void *buf, unsigned len);
#endif
