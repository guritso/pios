#pragma once
#include "drivers/video/boot-logo.h"

#ifdef PIOS_TRIAL_APPROVAL
/* Only used before proc_init and SD mount. The existing watchdog remains
 * armed. Ignore keys held across reset and consume the accepting release. */
static void trial_approval(void)
{
    int armed = 0, accepted = 0;
    unsigned start = sys_timer_ms();
    while (sys_timer_ms() - start < 30000u) {
        uint64_t down = keypad_pressed(KEYPAD_BASE->key_status);
        if (!down) {
            if (accepted) {
                KEYPAD_BASE->int_clr = 0xfff;
                return;
            }
            armed = 1;
        } else if (armed && !(down & (down - 1))) {
            unsigned i = 0;
            while (!(down & 1)) { down >>= 1; ++i; }
            unsigned key = sys_data.keytrn[0][i];
            if (key == '*') sys_exit();
            if (key == VITA_OK) accepted = 1;
        }
        sys_wait_ms(10);
    }
    sys_exit();
}
#endif

/* First frame uses the startup PIO path before the scheduler owns scanout. */
__attribute__((noinline, used))
void console_boot_logo(int trial)
{
    if (platform != VITA_BOARD) return;
    frame = back;
    memset(frame, 0, FRAME_BYTES);
    int left = (output_width() - 60) / 2, top = (output_height() - 72) / 2;
    for (int y = 0; y < 72; ++y) {
        for (int x = 0; x < 60; ++x) {
            unsigned pair = logo_alpha[y][x / 2];
            unsigned a = x & 1 ? pair & 15 : pair >> 4;
            unsigned r = (y < 48 ? 6 : 31) * a;
            unsigned g = (y < 48 ? 55 : 63) * a;
            unsigned b = (y < 48 ? 25 : 31) * a;
            frame[position(left+x,top+y)] =
                ((r+7)/15 << 11) | ((g+7)/15 << 5) | ((b+7)/15);
        }
    }
#ifdef PIOS_TRIAL_APPROVAL
    const char prompt[] = "OK: Keep  *: Revert";
    if (trial) line_at((output_width()-(sizeof prompt-1)*CELL_W)/2,
                       output_height()-18, prompt, 0xffff);
#else
    (void)trial;
#endif
    present(1);
#ifdef PIOS_TRIAL_APPROVAL
    if (trial) trial_approval();
#endif
}
