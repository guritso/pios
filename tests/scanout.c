#include <assert.h>
#include <stdint.h>
static unsigned clock_ms, starts, resets, done, logs;
static int vita_lcdc_done(void) { return done; }
static void vita_lcdc_abort(void) { resets++; }
static void vita_lcdc_start(uint16_t *p) { assert(p); starts++; }
static unsigned sys_timer_ms(void) { return clock_ms; }
#define klog(a,b,c) (logs++)
#include "drivers/video/scanout.h"

int main(void)
{
    struct scanout s = {0};
    uint16_t pixel;
    assert(scanout_poll(&s) == 1);
    clock_ms = UINT32_MAX - 40;
    scanout_start(&s, &pixel);
    for (int i = 0; i < 99; ++i) {
        ++clock_ms;
        assert(!scanout_poll(&s));
    }
    assert(starts == 1 && !logs && !resets);
    done = 1;
    assert(scanout_poll(&s) == 1 && s.completed == 1 && s.state == LCD_IDLE);
    done = 0;
    scanout_start(&s, &pixel);
    clock_ms += 100;
    assert(scanout_poll(&s) == -1 && resets == 1 && s.state == LCD_PIO);
    assert(scanout_poll(&s) == 1 && logs == 2 && starts == 2);
}
