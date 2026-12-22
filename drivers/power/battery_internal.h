#pragma once
#include <stdint.h>

enum {
    BAT_ADC = 0x300, BAT_CH = 0x304, BAT_DELAY = 0x348, BAT_DATA = 0x34c,
    BAT_IRQ_EN = 0x350, BAT_CLEAR = 0x354, BAT_RAW = 0x35c,
    BAT_MODULE = 0x408, BAT_CLOCK = 0x40c, BAT_RESET = 0x414,
    BAT_REFCLK = 0x534, BAT_STATUS = 0x55c,
    BAT_DETECT = 0x564, BAT_DROPS = 0x5a4
};
struct battery_io {
    int (*read)(unsigned reg, unsigned *value);
    int (*write)(unsigned reg, unsigned value);
    unsigned (*ms)(void);
};
struct battery_cal { unsigned raw_lo, raw_hi, mv_lo, mv_hi; };
enum battery_adc_state {
    BAD_NOT_PRESENT, BAD_PRESENCE_UNKNOWN, BAD_UNSUPPORTED, BAD_BUSY,
    BAD_IRQ_OWNER, BAD_HELD_RESET, BAD_IO, BAD_CONFIG, BAD_CLEAR_TIMEOUT,
    BAD_CONVERT_TIMEOUT, BAD_RESTORE, BAD_CLIPPED, BAD_PARTIAL, BAD_OK
};
struct battery_sample {
    int present, external, ready, cv_low, bat_ov, ext_ov, drops, raw, mv, percent;
    enum battery_adc_state adc_state;
    int adc_reg, initial_ctrl, initial_irq, initial_raw, initial_ref;
    int retry_reset, last_ctrl, last_raw;
    unsigned count;
};
int battery_calibration(const volatile uint32_t *image, struct battery_cal *out);
void battery_sample(const struct battery_io *io, const struct battery_cal *cal,
                    struct battery_sample *s);
