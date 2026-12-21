#pragma once
/* Only the scheduler owns this state. A submit transfers ownership of
 * the scanout surface to LCDC until completion or a hardware reset. */
enum lcd_state { LCD_IDLE, LCD_ACTIVE, LCD_PIO };
enum lcd_prime { LCD_PRIME_COMMAND, LCD_PRIME_DRAIN, LCD_PRIMED };
struct scanout {
    enum lcd_state state;
    enum lcd_prime prime;
    unsigned started, completed, stop_ms, start_ms;
    int waiting, irq_logged;
};

static int scanout_wait(struct scanout *s)
{
    unsigned now = sys_timer_ms();
    if (s->state == LCD_IDLE && !s->waiting) {
        s->started = now;
        s->waiting = 1;
    }
    if (now - s->started < 100) return 0;
    /* Do not give the CPU back a DMA-owned surface until reset. */
    vita_lcdc_abort();
    s->state = LCD_PIO;
    s->waiting = 0;
    klog("lcd", "LCDC", "timeout, reset to PIO");
    return -1;
}

static int scanout_poll(struct scanout *s, int enabled)
{
    if (!enabled) return 1;
    int idle = vita_lcm_idle();
    if (s->state == LCD_PIO) {
        /* Recover the known-good line writer as soon as the actual bus is
         * idle. Keep scheduling while it is still busy, never enter PIO's
         * synchronous writes on a wedged bus. */
        if (!idle && !s->waiting)
            klog("lcd", "LCM", "PIO waiting for idle");
        else if (idle && s->waiting)
            klog("lcd", "LCM", "PIO bus idle");
        s->waiting = !idle;
        return idle;
    }
    if (!idle) return scanout_wait(s);
    if (s->state == LCD_ACTIVE) {
        /* A DMA completion bit may precede the last parallel bus cycle.
         * Do not even consume the latch until the bus is quiescent. */
        int completion = vita_lcdc_done();
        if (!completion) return scanout_wait(s);
        if (completion == 2 && !s->irq_logged) {
            s->irq_logged = 1;
            klog("lcd", "LCDC", "IRQ22 completion");
        }
        s->stop_ms = sys_timer_ms();
        s->state = LCD_IDLE;
        if (!s->completed++) klog("lcd", "LCDC", "first frame complete");
    }
    if (s->prime == LCD_PRIME_COMMAND) {
        /* A previously busy bus is now idle; command drain gets its own
         * deadline rather than inheriting initial idle wait time. */
        s->waiting = 0;
        vita_lcm_ramwr();
        s->prime = LCD_PRIME_DRAIN;
        return scanout_wait(s);
    }
    if (s->prime == LCD_PRIME_DRAIN) {
        vita_lcm_pixels();
        s->prime = LCD_PRIMED;
    }
    s->waiting = 0;
    return 1;
}

static void scanout_start(struct scanout *s, uint16_t *pixels)
{
    unsigned begin = sys_timer_ms();
    vita_lcdc_start(pixels);
    s->started = sys_timer_ms();
    s->start_ms = s->started - begin;
    s->state = LCD_ACTIVE;
}
