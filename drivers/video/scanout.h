#pragma once
/* Only the scheduler owns this state. A submit transfers ownership of
 * the scanout surface to LCDC until completion or a hardware reset. */
enum lcd_state { LCD_IDLE, LCD_ACTIVE, LCD_PIO };
struct scanout {
    enum lcd_state state;
    unsigned started, completed;
};

static int scanout_poll(struct scanout *s)
{
    if (s->state != LCD_ACTIVE) return 1;
    if (vita_lcdc_done()) {
        s->state = LCD_IDLE;
        if (!s->completed++) klog("lcd", "LCDC", "first frame complete");
        return 1;
    }
    /* A dead controller must never stall the scheduler or cause CPU
     * writes to a buffer still owned by the display bus master. */
    if (sys_timer_ms() - s->started < 100) return 0;
    vita_lcdc_abort();
    s->state = LCD_PIO;
    klog("lcd", "LCDC", "timeout, reset to PIO");
    return -1;
}

static void scanout_start(struct scanout *s, uint16_t *pixels)
{
    s->started = sys_timer_ms();
    vita_lcdc_start(pixels);
    s->state = LCD_ACTIVE;
}
