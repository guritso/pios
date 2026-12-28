#pragma once
#include "battery_internal.h"

enum { CHGR_CTRL0=0x550, CHGR_CTRL1=0x554, CHGR_CTRL2=0x558 };
enum charge_phase {
    CH_UNKNOWN, CH_OFFLINE, CH_NO_PACK, CH_OV_BAT, CH_OV_INPUT, CH_WAIT,
    CH_STANDBY, CH_PRECHARGE, CH_CC, CH_CV_LOW, CH_POWERED
};
enum charge_request { CH_HOLD, CH_START, CH_CONTINUE, CH_STOP, CH_RESTART };
enum charge_reason { CR_NONE, CR_UNPLUG, CR_TIMEOUT, CR_CV, CR_OV, CR_MISSING, CR_IO, CR_SUPPLY };
struct charge_cycle {
    enum charge_phase phase;
    enum charge_request request;
    enum charge_reason reason;
    unsigned cv_count, started, elapsed, active, stopped;
};
struct charger_regs { int ctrl[3]; };
void charger_step(struct charge_cycle *, const struct battery_sample *,
                  const struct charger_regs *, unsigned now);
void charger_read(const struct battery_io *, struct charger_regs *);
void charger_observe(const struct battery_io *, const struct battery_sample *, unsigned now,
                     int raw4, int converted);
