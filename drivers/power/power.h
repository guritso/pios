#pragma once
#include <stdint.h>
#include <stdio.h>
#include "syscode.h"

#include "shutdown.h"

static int shutdown_read(uint32_t reg,uint32_t *value)
{
    *value=adi_read(reg);
    return 0;
}
static int shutdown_write(uint32_t reg,uint32_t value)
{
    adi_write(reg,value);
    return 0;
}
static void power_off(void)
{
    sys_brightness(0);
    if (!vita_shutdown(shutdown_read,shutdown_write)) sys_wait_ms(1000);
    // If power remains, exit through the SDK watchdog instead of hanging.
    sys_exit();
    for (;;) {}
}

__attribute__((noinline)) static int red_down(void)
{
    return adi_read(0x82001200) & 2;
}
