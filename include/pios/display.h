#pragma once
#include <stdint.h>

enum { FB_WIDTH = 160, FB_HEIGHT = 128, FB_BYTES = FB_WIDTH * FB_HEIGHT * 2 };
/* /dev/fb0 ioctl: argument 1 requests the next scheduler turn instead of
 * waiting for the normal display period; argument 0 restores the default. */
enum { FBIO_IMMEDIATE = 0x4601 };
/* SYS_DISPLAY_CAPTURE: dest, FB_BYTES, flags=0. Snapshot of the last
 * completed LCD submission, logical 160×128 rows of little-endian RGB565. */
/* HUD v1: the caller provides sizeof(struct display_hud_status). */
enum display_hud_op { HUD_STATUS, HUD_ON, HUD_OFF, HUD_TOGGLE };
enum { HUD_ABI_VERSION = 1, HUD_ENABLED = 1, HUD_GRAPHICS = 2, HUD_CPU_VALID = 4 };
struct display_hud_status {
    uint32_t version, flags, frames, fps, frame_ms, cpu_percent, ram_kib;
};
#ifdef PIOS_DISPLAY_DRIVER
int display_capture(uint8_t *out);
void display_hud_apply(unsigned op, struct display_hud_status *out);
int display_hud_cpu(int pid, unsigned *ms);
extern int fb_owner;
int fb_open(int pid);
void fb_close(void);
int fb_write(const void *buf, unsigned len);
void fb_set_immediate(int enabled);
#endif
