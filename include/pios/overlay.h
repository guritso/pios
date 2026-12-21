#pragma once
#include <stdint.h>

enum {
    PIOS_OVERLAY_VERSION = 1,
    PIOS_OVERLAY_RGB565 = 1,
    PIOS_OVERLAY_HEADER_BYTES = 16,
    PIOS_OVERLAY_MAX_PIXELS = 2560,
};

/* /dev/overlay0 accepts one complete packet per write: this 16-byte
 * little-endian header, then width*height tightly packed little-endian
 * RGB565 pixels in row order. Coordinates are logical 160x128 pixels;
 * reserved must be zero. A valid header with x/y/width/height all zero
 * and no pixel data hides the overlay, while a zero-byte write is a no-op. */
struct pios_overlay_frame {
    uint16_t version, format, x, y, width, height;
    uint32_t reserved;
};

/* On an attached session's read-only descriptor, pass zero and get the
 * writable owner's PID (or zero for no owner). The query never acquires it. */
enum { OVERLAYIO_GET_OWNER = 0x4f01 };

#ifdef PIOS_OVERLAY_DRIVER
int overlay_get_owner(void);
int overlay_open(int pid);
void overlay_close(void);
int overlay_write(const void *buf, unsigned len);
#endif
