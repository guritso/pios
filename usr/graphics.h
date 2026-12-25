#pragma once
#include "env.h"
#include "pios/display.h"

/* Screen selection is application policy. The device enforces access. */
static inline int display_open(const char *program)
{
    const char *display = getenv("DISPLAY");
    if (!display || !*display || !str_eq(display, ":0")) {
        err_text(program);
        err_text(!display || !*display ? ": DISPLAY is unset" : ": unknown display");
        return -ENODEV_;
    }
    int fd = sys_open("/dev/fb0", O_WRONLY);
    if (fd < 0) put_err(fd);
    return fd;
}

/* Return the current native output geometry. Old kernels provide the
 * existing landscape surface; malformed information is not accepted. */
static inline unsigned display_output_geometry(void)
{
    struct display_info info;
    int rc=svc3(SYS_DISPLAY_STATS,DISPLAY_STATS_INFO,(uintptr_t)&info,sizeof info);
    if(rc==0 && info.version==DISPLAY_INFO_VERSION &&
       ((info.logical_width==160 && info.logical_height==128) ||
        (info.logical_width==128 && info.logical_height==160)))
        return DISPLAY_GEOMETRY(info.logical_width,info.logical_height);
    return DISPLAY_GEOMETRY(FB_WIDTH,FB_HEIGHT);
}
/* Negotiate a surface; only an older kernel may require landscape fallback.
 * A failed new-kernel request must never be interpreted as a geometry change. */
static inline unsigned display_surface_geometry(int fd)
{
    unsigned g=display_output_geometry();
    int rc=svc3(SYS_IOCTL,fd,FBIO_SET_GEOMETRY,g);
    if(rc==0)return g;
    rc=svc3(SYS_IOCTL,fd,FBIO_GET_GEOMETRY,0);
    if(rc>0)return (unsigned)rc;
    return DISPLAY_GEOMETRY(FB_WIDTH,FB_HEIGHT);
}

/* Optional foreground-scoped inactivity inhibition. There is no clock
 * polling or persistent policy change in the application. */
static inline int display_keep_awake(int fd,unsigned enabled)
{ return svc3(SYS_IOCTL,fd,FBIO_KEEP_AWAKE_SET,enabled); }
