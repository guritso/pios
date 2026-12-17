#pragma once
#include <stdint.h>
#include <stdio.h>
#include "syscode.h"

/* SC6531E only. Stock image 3c537da7, Thumb 0xae6 -> 0xa4c(0).
 * Reproduce the final regulator and power-down sequence at 0xa70..0xae0.
 * Leave the RTC and charging configuration alone. */
static void power_off(void)
{
    static const uint8_t rails[] = {0x84,0x9c,0x7c,0x54,0x48,0x60,0x38,0x6c};
    sys_brightness(0);
    for (unsigned i = 0; i < sizeof rails; ++i) {
        uint32_t reg = 0x82001400 + rails[i];
        adi_write(reg, adi_read(reg) | 1);
    }
    adi_write(0x82001588, 0x6e7f);
    for (unsigned i = 0; i < 10000; ++i) {
        if (adi_read(0x82001588) & 0x8000) {
            adi_write(0x82001418, adi_read(0x82001418) | 0x1f);
            sys_wait_ms(1000);
            break;
        }
    }
    // If power remains, exit through the SDK watchdog instead of hanging.
    sys_exit();
    for (;;) {}
}

__attribute__((noinline)) static int red_down(void)
{
    return adi_read(0x82001200) & 2;
}
