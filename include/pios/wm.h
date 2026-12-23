#pragma once
#include <stdint.h>
#define WM_DEVICE "/dev/wm0"
enum { WMIO_WAIT = 0x5701, WMIO_NEXT, WMIO_FOCUS, WMIO_COPY, WMIO_KEY, WMIO_SIGNAL };
enum { WM_CHANGE = 1u, WM_DAMAGE = 2u, WM_KEYS = 4u };
/* NEXT: pass after=0 to start; returns 1 and the next pid, 0 at end.
 * Damage is cumulative and clears only after COPY covers the whole box.
 * Coordinates are in the client's native RGB565 framebuffer. */
struct wm_client {
    uint32_t after, pid, pgid, revision;
    char name[32];
    uint16_t dx, dy, dw, dh;
};
struct wm_copy { uint32_t pid,x,y,w,h,stride; uint16_t *pixels; };
struct wm_signal { uint32_t pid,signal; };
/* WAIT takes milliseconds or UINT32_MAX (forever). It returns event flags
 * or zero on timeout. FOCUS takes pid or 0 (server). KEY takes an input_event;
 * its destination is always the current focus. */
