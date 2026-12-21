#include <assert.h>
#include <stdint.h>
static unsigned clock_ms, starts, resets, done, logs, busy, commands, pixel_mode, reads;
static int vita_lcm_idle(void) { return !busy; }
static void vita_lcm_ramwr(void) { assert(!busy); commands++; }
static void vita_lcm_pixels(void) { assert(!busy); pixel_mode++; }
static int vita_lcdc_done(void) { assert(!busy); reads++; return done; }
static void vita_lcdc_abort(void) { resets++; }
static void vita_lcdc_start(uint16_t *p) { assert(p && !busy && pixel_mode == 1); starts++; clock_ms += 2; }
static unsigned sys_timer_ms(void) { return clock_ms; }
#define klog(a,b,c) (logs++)
#include "drivers/video/scanout.h"

int main(void)
{
    struct scanout s = {0};
    uint16_t pixel;
    clock_ms = UINT32_MAX - 41;
    busy = 1;
    assert(scanout_poll(&s, 0) == 1 && !commands); /* Unknown panel. */
    assert(!scanout_poll(&s, 1) && !commands);
    busy = 0;
    assert(!scanout_poll(&s, 1) && commands == 1 && !pixel_mode);
    busy = 1;
    ++clock_ms;
    assert(!scanout_poll(&s, 1) && commands == 1 && !pixel_mode);
    busy = 0;
    assert(scanout_poll(&s, 1) == 1 && s.prime == LCD_PRIMED);
    scanout_start(&s, &pixel);
    for (int i = 0; i < 99; ++i) {
        ++clock_ms;
        assert(!scanout_poll(&s, 1));
    }
    assert(starts == 1 && !logs && !resets && s.start_ms == 2);
    done = 1;
    busy = 1;
    assert(!scanout_poll(&s, 1) && s.state == LCD_ACTIVE && !s.completed && reads == 99);
    busy = 0;
    assert(scanout_poll(&s, 1) == 1 && s.completed == 1 && s.state == LCD_IDLE);
    assert(s.stop_ms - s.started == 99); /* Timestamp wrap. */
    scanout_start(&s, &pixel);
    clock_ms += 100;
    busy = 1;
    assert(scanout_poll(&s, 1) == -1 && resets == 1 && s.state == LCD_PIO);
    assert(!scanout_poll(&s, 1) && !scanout_poll(&s, 1) && logs == 3);
    busy = 0;
    assert(scanout_poll(&s, 1) == 1 && logs == 4 && starts == 2);
    assert(commands == 1 && pixel_mode == 1);
}
