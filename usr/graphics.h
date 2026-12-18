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
