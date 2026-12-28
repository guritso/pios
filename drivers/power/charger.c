/* SC6531E charger. The observation backend has no actuator. A policy
 * decision is never evidence that the PMU performed the requested action. */
#include <stdio.h>
#include "pios.h"
#include "pios/charger.h"
#include "charger.h"

enum { CV_OBSERVATIONS=10, CYCLE_MS=18000u*1000, RESTART_MV=4160 };
static const char *const phases[] = {
    "unknown","offline","no-pack","battery-ov","input-ov","waiting",
    "standby","precharge-range","cc-enabled","cv-low","powered"
};
static const char *const requests[] = {"hold","start","continue","stop","restart"};
static const char *const reasons[] = {
    "none","unplug","timeout","cv-threshold","overvoltage","no-pack","io","supply"
};

void charger_read(const struct battery_io *io, struct charger_regs *r)
{
    for (unsigned i=0;i<3;i++) {
        unsigned v;
        r->ctrl[i] = io && io->read(CHGR_CTRL0+4*i,&v) && v!=0xffff ? (int)v : -1;
    }
}

static enum charge_phase phase(const struct battery_sample *b, const struct charger_regs *r)
{
    if (b->bat_ov==1) return CH_OV_BAT;
    if (b->ext_ov==1) return CH_OV_INPUT;
    if (b->present==0) return CH_NO_PACK;
    if (b->external==0) return CH_OFFLINE;
    if (b->present!=1 || b->external!=1 || b->ready<0 || b->cv_low<0 ||
        b->bat_ov<0 || b->ext_ov<0 || r->ctrl[0]<0 || r->ctrl[1]<0 || r->ctrl[2]<0)
        return CH_UNKNOWN;
    if (!b->ready) return CH_WAIT;
    if (r->ctrl[0]&1) return CH_STANDBY;
    if (b->cv_low) return CH_CV_LOW;
    /* Hardware owns low-voltage startup. CC_EN describes configuration,
       not measured current. No status bit identifies early CV. */
    if (b->mv>=0 && b->mv<3050) return CH_PRECHARGE;
    return (r->ctrl[2]&2) ? CH_CC : CH_POWERED;
}

static void stop(struct charge_cycle *c, enum charge_reason reason)
{
    c->active=0;
    c->stopped=1;
    c->request=CH_STOP;
    c->reason=reason;
}

void charger_step(struct charge_cycle *c, const struct battery_sample *b,
                  const struct charger_regs *r, unsigned now)
{
    c->phase=phase(b,r);
    if (c->active) c->elapsed=now-c->started;
    if (c->phase==CH_OFFLINE) {
        *c=(struct charge_cycle){.phase=CH_OFFLINE,.reason=CR_UNPLUG};
        return;
    }
    if (c->reason==CR_UNPLUG) c->reason=CR_NONE;
    if (c->phase==CH_OV_BAT || c->phase==CH_OV_INPUT) { stop(c,CR_OV); return; }
    if (c->phase==CH_NO_PACK) { stop(c,CR_MISSING); return; }
    if (c->phase==CH_UNKNOWN || b->adc_state!=BAD_OK || b->mv<0) {
        c->phase=CH_UNKNOWN;
        if (!c->stopped) stop(c,CR_IO);
        else c->request=CH_HOLD;
        return;
    }
    if (c->phase==CH_WAIT) {
        if (c->active) stop(c,CR_SUPPLY);
        else c->request=CH_HOLD;
        return;
    }
    if (c->request==CH_RESTART && c->phase!=CH_STANDBY) {
        /* A new cycle requires an observed power-up after standby. */
        *c=(struct charge_cycle){.phase=c->phase};
    }
    if (c->stopped) {
        /* Never pretend a requested stop has actually occurred. A low
           reading under power must not repeatedly reset the CV counter. */
        if (c->phase!=CH_STANDBY) { c->request=CH_STOP; return; }
        c->request=CH_HOLD;
        if (c->reason!=CR_CV || b->mv>RESTART_MV) return;
        c->request=CH_RESTART;
        return;
    }
    if (c->phase==CH_STANDBY) {
        c->request=CH_HOLD;
        return;
    }
    if (!c->active) {
        c->active=1;
        c->started=now;
        c->request=CH_START;
    } else c->request=CH_CONTINUE;
    /* Stock 0x2b4fa counts qualifying observations, not consecutive
       seconds. Use elapsed time for the independent maximum duration. */
    if (c->elapsed>=CYCLE_MS) stop(c,CR_TIMEOUT);
    else if (c->phase==CH_CV_LOW && ++c->cv_count>=CV_OBSERVATIONS) stop(c,CR_CV);
}

static struct charge_cycle cycle;
static struct charger_regs regs;
static unsigned sampled, valid;
static int voltage, external, ready, cv, bat_ov, input_ov;

static int adc4, estimate=-1, mean=-1;
static unsigned history[8], sum, cursor, factor;

/* Stock 0x2b226 uses the factor selected at 0x2b270. Only the stock
   adapter profiles with an unambiguous matching CTRL1 code qualify.
   Never infer current from a programmed limit alone. */
static void current_sample(int raw, int converted)
{
    adc4=raw;
    int code=regs.ctrl[1]<0 ? -1 : (regs.ctrl[1]>>10)&31;
    unsigned f=code==3 ? 450 : code==6 ? 600 : 0;
    if (raw<=0 || converted<=0 || !f || regs.ctrl[2]<0 || !(regs.ctrl[2]&2) ||
        (cycle.phase!=CH_CC && cycle.phase!=CH_CV_LOW)) {
        factor=0;
        estimate=mean=-1;
        return;
    }
    estimate=(unsigned)converted*f*241u/576000u;
    if (factor!=f) {
        factor=f;
        cursor=0;
        sum=8u*estimate;
        for (unsigned i=0;i<8;i++) history[i]=estimate;
    } else {
        sum=sum-history[cursor]+estimate;
        history[cursor]=estimate;
        cursor=(cursor+1)&7;
    }
    mean=sum>>3;
}

void charger_observe(const struct battery_io *io, const struct battery_sample *b, unsigned now,
                     int raw4, int converted)
{
    struct charge_cycle old=cycle;
    charger_read(io,&regs);
    charger_step(&cycle,b,&regs,now);
    current_sample(raw4,converted);
    voltage=b->mv;
    external=b->external;
    ready=b->ready;
    cv=b->cv_low;
    bat_ov=b->bat_ov;
    input_ov=b->ext_ov;
    sampled=now;
    if (!valid || cycle.phase!=old.phase || cycle.reason!=old.reason ||
        cycle.request!=old.request) {
        klog("charger",phases[cycle.phase],reasons[cycle.reason]);
        if (cycle.request==CH_STOP || cycle.request==CH_RESTART)
            klog("charger","observe-only",requests[cycle.request]);
    }
    valid=1;
}

__attribute__((noinline)) unsigned charger_snapshot(char *out, unsigned cap)
{
    if (!cap) return 0;
    int n, factory=0;
#ifdef PIOS_PAN
    factory=charger_factory_trim();
#endif
    if (!valid) n=snprintf(out,cap,"mode=observe\nstate=unknown\n");
    else n=snprintf(out,cap,
        "mode=observe\nstate=%s\nrequest=%s\nreason=%s\nsampled_ms=%u\n"
        "cycle_ms=%u\ncv_count=%u\nmV=%d\nexternal=%d\nready=%d\ncv_low=%d\n"
        "vbat_ov=%d\nvchg_ov=%d\nctrl0=%d\nctrl1=%d\nctrl2=%d\n"
        "trim=%d\nfactory_trim=%d\nefuse_error=%d\npower_down=%d\ncc_enabled=%d\n"
        "adc4=%d\nstock_est_mA=%d\nstock_avg_mA=%d\n",
        phases[cycle.phase],requests[cycle.request],reasons[cycle.reason],sampled,
        cycle.elapsed,cycle.cv_count,voltage,external,ready,cv,bat_ov,input_ov,
        regs.ctrl[0],regs.ctrl[1],regs.ctrl[2],
        regs.ctrl[0]<0?-1:(regs.ctrl[0]>>6)&63, factory>0?factory:-1, factory<0?factory:0,
        regs.ctrl[0]<0?-1:regs.ctrl[0]&1,regs.ctrl[2]<0?-1:(regs.ctrl[2]>>1)&1,
        adc4,estimate,mean);
    return n<0 ? 0 : (unsigned)n<cap ? (unsigned)n : cap-1;
}
