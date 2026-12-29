#pragma once

/* SYS_LIGHT: r0=1..100 is the unchanged display brightness ABI.
 * Other light operations use distinct r0 values; r1 is the write argument.
 * A keypad read returns 0 for off, or 1 + the hardware current code. */
enum {
    LIGHT_KEYPAD_READ = 0x100,
    LIGHT_KEYPAD_WRITE,
    LIGHT_DISPLAY_READ, /* Current requested LCD backlight percentage. */
    LIGHT_IDLE_DIM_READ, /* Seconds of physical inactivity; zero disables. */
    LIGHT_IDLE_OFF_READ,
    LIGHT_IDLE_SET,      /* r1 dim seconds, r2 off seconds; persistent. */
    LIGHT_IDLE_STATE_READ,
    LIGHT_DISPLAY_PULSE, /* r1 percentage of normal brightness, r2 duration in ms. */
    LIGHT_IDLE_INHIBITOR_READ, /* PID actively inhibiting display inactivity, or 0. */
    LIGHT_KEYPAD_LEVEL_GET, /* Saved intensity for physical keypresses. */
    LIGHT_KEYPAD_LEVEL_SET, /* 0 disables automatic illumination. */
    KEYLIGHT_STOCK_LEVEL = 6 /* code 5: 5.4 mA nominal on this board */
};

/* At most a signed-wrap-safe millisecond interval. No artificial UI limit
 * is imposed on callers. When both are enabled, dim must precede off. */
enum { LIGHT_IDLE_MAX_SECONDS = 0x7fffffff / 1000,
       LIGHT_IDLE_AWAKE = 0, LIGHT_IDLE_DIM, LIGHT_IDLE_OFF };
