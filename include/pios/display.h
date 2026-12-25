#pragma once
#include <stdint.h>

enum { FB_WIDTH = 160, FB_HEIGHT = 128, FB_BYTES = FB_WIDTH * FB_HEIGHT * 2 };
/* /dev/fb0 ioctl: argument 1 requests event-driven presentation (subject
 * to global policy and a free DMA slot); argument 0 withdraws the request.
 * New physical owners default to event-driven presentation; explicitly
 * selecting 0 keeps compatibility with the periodic physical writer. A
 * window's 1 request is honored by its visible compositor's presenter. */
enum { FBIO_IMMEDIATE = 0x4601, FBIO_WAIT_WRITABLE, FBIO_SET_GEOMETRY, FBIO_GET_GEOMETRY,
       FBIO_KEEP_AWAKE_SET, FBIO_KEEP_AWAKE_GET };
/* SET 0 or 1; GET argument 0 returns the per-FD request. An enabled
 * request inhibits inactivity only while this surface is actually focused.
 * Close/exit/revoke drops the request; no persistent policy changes. */
/* Explicit surface geometry is packed as width:height (16 bits each).
 * The legacy default is 160x128. The other supported surface is 128x160.
 * SET returns 0; GET returns the packed current geometry. Existing FDs
 * retain their geometry across output rotation until explicitly changed.
 * SET describes the next complete write, not the last submitted pixels. */
#define DISPLAY_GEOMETRY(w,h) (((uint32_t)(w)<<16)|(uint32_t)(h))
#define DISPLAY_GEOMETRY_WIDTH(g) ((unsigned)(g)>>16)
#define DISPLAY_GEOMETRY_HEIGHT(g) ((unsigned)(g)&0xffffu)
/* Native capture flags: 1 + expected output rotation/90. A mismatched
 * rotation returns EAGAIN, whereas flag zero preserves the legacy ABI. */
#define DISPLAY_CAPTURE_NATIVE(degrees) (1u+(unsigned)(degrees)/90u)
/* /dev/fb0 wait: low 31 bits are the timeout in ms (0 to poll).
 * The optional high bit also watches the caller's owned /dev/input0 for
 * keys, not synthetic ticks. Returns a positive mask or a negative errno.
 * WRITE means a pending frame will not be replaced by the next write,
 * even if a different frame is still in flight. It is not panel VSYNC. */
#define FB_WAIT_INPUT UINT32_C(0x80000000)
enum { FB_READY_WRITE = 1, FB_READY_INPUT = 2 };
/* SYS_DISPLAY_CAPTURE: dest, FB_BYTES, flags=0 preserves legacy 160x128
 * size (portrait output fitted without crop). Native flags capture exact
 * logical output dimensions. Both include the last submitted overlay. */
/* Read-only display statistics. ABI slots 1–3 formerly selected renderer
 * state; they are invalid. The two status layouts retain their wire format. */
enum display_stats_op { DISPLAY_STATS_STATUS = 0, DISPLAY_STATS_TIMING = 4, DISPLAY_STATS_TRAFFIC = 5, DISPLAY_STATS_INFO = 6 };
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
/* Physical mode and user policy are distinct. Unknown refresh is zero;
 * DMA/LCM completion never implies physical vertical synchronization. */
enum { DISPLAY_INFO_VERSION = 1, DISPLAY_FORMAT_RGB565 = 1,
       DISPLAY_INFO_VSYNC = 1, DISPLAY_INFO_REFRESH_VALID = 2 };
struct display_info {
    uint32_t version,physical_width,physical_height,logical_width,logical_height;
    uint32_t rotation,format,refresh_millihz,flags,max_fps;
};
enum { DISP_FPS_GET = 0x100, DISP_FPS_SET, DISP_ROTATION_SET,
       DISP_MODE_GET_CONFIG, DISP_MODE_SET_CONFIG, DISP_FPS_MAX = 1000 };
enum display_mode {
    DISP_QUERY, DISP_PIO, DISP_PIO_FULL, DISP_LCDC, DISP_DIRTY, DISP_OSD, DISP_MODES
};
#ifdef PIOS_DISPLAY_DRIVER
int display_mode(unsigned mode);
int display_mode_validate(unsigned mode);
int display_control(unsigned op,unsigned value);
void display_set_fps(unsigned fps);
void display_rotation_request(unsigned degrees);
void display_info_read(struct display_info *out);
void fb_present_kick(void);
void display_traffic_read(struct display_traffic *out);
int display_capture(uint8_t *out);
int display_capture_native(uint8_t *out,unsigned flags);
void display_status_read(struct display_status *out);
void display_timing_read(struct display_timing *out);
int display_owner_cpu(int pid, unsigned *ms);
extern int fb_owner;
int fb_open(int pid);
void fb_close(void);
int fb_write(const void *buf, unsigned len);
/* Internal scheduler-only path: page-backed logical RGB565 surface,
 * immutable during this call. LCDC never sees these pages. */
int fb_write_pages(const uintptr_t *pages, const uint32_t *rows,unsigned geometry);
int fb_set_geometry(unsigned geometry);
unsigned fb_get_geometry(void);
int fb_keep_awake_set(unsigned enabled);
unsigned fb_keep_awake_get(void);
void fb_set_immediate(int enabled);
int fb_writable(void);
#endif
