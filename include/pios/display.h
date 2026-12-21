#pragma once
#include <stdint.h>

enum { FB_WIDTH = 160, FB_HEIGHT = 128, FB_BYTES = FB_WIDTH * FB_HEIGHT * 2 };
/* /dev/fb0 ioctl: argument 1 requests the next scheduler turn instead of
 * waiting for the normal display period; argument 0 restores the default. */
enum { FBIO_IMMEDIATE = 0x4601, FBIO_WAIT_WRITABLE };
/* /dev/fb0 wait: low 31 bits are the timeout in ms (0 to poll).
 * The optional high bit also watches the caller's owned /dev/input0 for
 * keys, not synthetic ticks. Returns a positive mask or a negative errno.
 * WRITE means a pending frame will not be replaced by the next write,
 * even if a different frame is still in flight. It is not panel VSYNC. */
#define FB_WAIT_INPUT UINT32_C(0x80000000)
enum { FB_READY_WRITE = 1, FB_READY_INPUT = 2 };
/* SYS_DISPLAY_CAPTURE: dest, FB_BYTES, flags=0. Snapshot of the last
 * submitted image, logical 160×128 rows of little-endian RGB565. */
/* Read-only display statistics. ABI slots 1–3 formerly selected renderer
 * state; they are invalid. The two status layouts retain their wire format. */
enum display_stats_op { DISPLAY_STATS_STATUS = 0, DISPLAY_STATS_TIMING = 4, DISPLAY_STATS_TRAFFIC = 5 };
struct display_traffic {
    uint32_t mode, frames, pixels, osd_frames, timeouts;
};
enum { DISPLAY_STATUS_VERSION = 1, DISPLAY_GRAPHICS = 2, DISPLAY_CPU_VALID = 4 };
struct display_status {
    uint32_t version, flags, frames, fps, frame_ms, cpu_percent, ram_kib;
};
enum { DISPLAY_TIMING_VERSION = 1, DISPLAY_SCANOUT_PIO = 1, DISPLAY_SCANOUT_LCDC = 2 };
struct display_timing {
    uint32_t version, mode, submitted, completed, timeouts;
    uint32_t prepare_ms, start_ms, done_ms;
};
enum display_mode {
    DISP_QUERY, DISP_PIO, DISP_PIO_FULL, DISP_LCDC, DISP_DIRTY, DISP_OSD, DISP_MODES
};
#ifdef PIOS_DISPLAY_DRIVER
int display_mode(unsigned mode);
void display_traffic_read(struct display_traffic *out);
int display_capture(uint8_t *out);
void display_status_read(struct display_status *out);
void display_timing_read(struct display_timing *out);
int display_owner_cpu(int pid, unsigned *ms);
extern int fb_owner;
int fb_open(int pid);
void fb_close(void);
int fb_write(const void *buf, unsigned len);
void fb_set_immediate(int enabled);
int fb_writable(void);
#endif
