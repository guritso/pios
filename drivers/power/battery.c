/* SC6531E telemetry only. No charger, protection or power-policy writes. */
#include <stdio.h>
#include "pios.h"
#include "pios/battery.h"
#include "battery_internal.h"
#include "charger.h"
#include "gauge.h"
#include "../mtd/flash_ro.h"
#include "../mtd/nv.h"

int battery_calibration(const volatile uint32_t *map, struct battery_cal *out)
{
    /* Known stock Vita layout only. Both redundant factory NV copies must
       carry the same two measured ADC codes for their 4.2/3.6 V references. */
    if (!flash_ro_has_layout(map)) return 0;
    const volatile uint16_t *f = (const volatile uint16_t *)map;
    unsigned a = 0x3adc78 / 2, b = 0x3bdc80 / 2;
    /* The second copy is the live NV item 0x18e (a mirror of the
       factory blob), not an arbitrary byte match in a recycled block. */
    const volatile uint16_t *item = f + 0x3b8000/2;
    if (item[0] != 0x18e || item[2] != 0x18e || item[3] != 0x6b18) return 0;
    static const unsigned short marker[] = {6, 8, 0x201, 0};
    for (unsigned i = 0; i < 4; ++i) {
        if (f[a - 20 + i] != marker[i] || f[b - 20 + i] != marker[i] ||
            f[a + i] != f[b + i]) return 0;
    }
    unsigned hi = f[a+1], lo = f[a+3];
    if (f[a] != 4200 || f[a+2] != 3600 || !lo || hi >= 4095 ||
        hi <= lo || hi-lo < 200 || hi-lo > 1024) return 0;
    *out = (struct battery_cal){lo, hi, f[a+2], f[a]};
    return 1;
}

static int adc_read(const struct battery_io *io, struct battery_sample *s,
                    unsigned reg, unsigned *v)
{
    if (io->read(reg, v) && *v != 0xffff) return 1;
    s->adc_state = BAD_IO; s->adc_reg = (int)reg;
    return 0;
}

static int adc_write(const struct battery_io *io, struct battery_sample *s,
                     unsigned reg, unsigned v)
{
    if (io->write(reg, v)) return 1;
    s->adc_state = BAD_IO; s->adc_reg = (int)reg;
    return 0;
}

/* RAW is in a different clock domain. Wait for both edges of SW-DONE rather
   than treating the first stale observation after a W1C as a hard failure. */
static int wait_done(const struct battery_io *io, struct battery_sample *s,
                     unsigned wanted, unsigned start)
{
    unsigned since = io->ms(), v;
    /* The stock timeout uses the 1 ms timer, not a CPU-speed-dependent
       count. A separate ceiling only protects against a stopped timer. */
    for (unsigned n=0; n<16384; ++n) {
        if (!adc_read(io, s, BAT_RAW, &v)) return 0;
        if ((v & 1) == wanted) return 1;
        unsigned now = io->ms();
        if (now-since >= 2 || now-start >= 4) break;
    }
    s->adc_state = wanted ? BAD_CONVERT_TIMEOUT : BAD_CLEAR_TIMEOUT;
    s->adc_reg = BAT_RAW;
    s->last_raw = (int)v;
    if (io->read(BAT_ADC,&v) && v!=0xffff) s->last_ctrl=(int)v;
    return 0;
}

/* Stock ADC descriptor 0x8de48, reset callback 0x2c752. This is only
   AUXADC's reset, not a reset of ADI, RTC, the charger or the PMU. */
static int reset_idle_adc(const struct battery_io *io, struct battery_sample *s,
                          unsigned ctrl)
{
    unsigned rst, ch, delay, asserted, released;
    if (!adc_read(io,s,BAT_RESET,&rst) || !adc_read(io,s,BAT_CH,&ch) ||
        !adc_read(io,s,BAT_DELAY,&delay)) return 0;
    if (rst&0x20) { s->adc_state=BAD_HELD_RESET; s->adc_reg=BAT_RESET; return 0; }
    s->retry_reset=1;
    /* Readback crosses ADI; keep the stock minimum ten CPU iterations on
       each edge as well. Always attempt release, even on a posted-I/O error. */
    int ok=adc_write(io,s,BAT_RESET,rst|0x20u);
    for (volatile unsigned n=0; n<10; ++n) {}
    int readback=io->read(BAT_RESET,&asserted) && asserted!=0xffff;
    if (!readback) asserted=rst;
    if (!io->write(BAT_RESET,asserted&~0x20u)) ok=0;
    for (volatile unsigned n=0; n<10; ++n) {}
    if (!io->read(BAT_RESET,&released) || released==0xffff || (released&0x20)) {
        /* Do not leave a successfully asserted reset high after a transient
           write failure. Never change another block's reset bits. */
        if (io->read(BAT_RESET,&released) && released!=0xffff)
            (void)io->write(BAT_RESET,released&~0x20u);
        s->adc_state=BAD_RESTORE; s->adc_reg=BAT_RESET; return 0;
    }
    /* The pulse returns the SW slot to reset defaults. Put back its saved
       settings before configuring our sample; do not replay a RUN strobe. */
    int ch_ok=io->write(BAT_CH,ch), delay_ok=io->write(BAT_DELAY,delay);
    int ctrl_ok=io->write(BAT_ADC,ctrl&~2u);
    if (!ch_ok || !delay_ok || !ctrl_ok) {
        s->adc_state=BAD_RESTORE; s->adc_reg=!ch_ok ? BAT_CH : !delay_ok ? BAT_DELAY : BAT_ADC;
        return 0;
    }
    if (!ok || !readback || !(asserted&0x20)) {
        s->adc_state=BAD_CONFIG; s->adc_reg=BAT_RESET; return 0;
    }
    return 1;
}

static int sample_adc_once(const struct battery_io *io, struct battery_sample *s, int recover, unsigned channel)
{
    struct saved { unsigned reg, mask, value; } saved[6];
    unsigned nsave = 0, val, ctl = 0, data, start = io->ms();
    unsigned raw[7], result = 0, owned = 0;
    const struct config { unsigned reg, mask, target; } config[] = {
        /* Stock ADIE_CLK_26M callback 0x2c378: enable the analog die's
           oscillator output. Do not alter wait, sleep, or force-on policy. */
        { BAT_REFCLK, 0x100, 0x100 },
        { BAT_MODULE, 0x20, 0x20 }, { BAT_CLOCK, 0x60, 0x60 },
        { BAT_ADC, 0x5, 0x5 }, { BAT_DELAY, 0xff, 0xe0 }, { BAT_CH, 0x7f, 0x60 | channel }
    };
    if (!adc_read(io, s, BAT_RESET, &val)) return -1;
    if (val & 0x20) { s->adc_state=BAD_HELD_RESET; s->adc_reg=BAT_RESET; return -1; }
    for (unsigned i=0; i<sizeof config/sizeof *config; ++i) {
        const struct config *c = &config[i];
        if (!adc_read(io, s, c->reg, &val)) goto restore;
        if (c->reg==BAT_REFCLK && !recover) s->initial_ref=(int)val;
        if (c->reg == BAT_ADC) {
            unsigned en, pending;
            s->initial_ctrl = (int)val;
            if (!adc_read(io, s, BAT_IRQ_EN, &en)) goto restore;
            s->initial_irq = (int)en;
            if (!adc_read(io, s, BAT_RAW, &pending)) goto restore;
            s->initial_raw = (int)pending;
            /* Never consume another client's interrupt or stop a conversion
               in flight. A masked DONE with an idle software slot is not an
               owner: stock 0x11052 clears it before each new conversion. */
            if (en & 1) { s->adc_state=BAD_IRQ_OWNER; s->adc_reg=BAT_IRQ_EN; goto restore; }
            if ((val & 2) && !(pending & 1)) {
                s->adc_state=BAD_BUSY; s->adc_reg=BAT_ADC; goto restore;
            }
            if (recover) {
                /* The caller timed out with no samples, and has fully
                   restored the first attempt. Only reset a disabled,
                   idle converter with no pending data or enabled IRQ. */
                if ((val&~4u) || en || pending) {
                    s->adc_state=BAD_BUSY; s->adc_reg=BAT_ADC; goto restore;
                }
                if (!reset_idle_adc(io,s,val)) goto restore;
            }
            /* RUN is a command, not saved configuration. Never replay it. */
            val &= ~2u;
        }
        unsigned set = (val & ~c->mask) | c->target;
        if (c->reg == BAT_ADC) ctl = set;
        if (set == val && !(c->reg == BAT_ADC && (s->initial_ctrl & 2))) continue;
        saved[nsave++] = (struct saved){c->reg, c->mask, val};
        if (!adc_write(io, s, c->reg, set)) goto restore;
        unsigned readback;
        if (!adc_read(io, s, c->reg, &readback)) goto restore;
        if (((readback ^ set) & c->mask) != 0) {
            s->adc_state=BAD_CONFIG; s->adc_reg=(int)c->reg; goto restore;
        }
    }
    for (unsigned i=0; i<7; ++i) {
        /* Prefer seven samples. Do not block another scheduler slice just
           to fill a median if valid, fresh conversion(s) already finished. */
        if (io->ms()-start >= 4) {
            if (i) break;
            s->adc_state=BAD_CONVERT_TIMEOUT; s->adc_reg=BAT_ADC; goto restore;
        }
        owned = 1;
        if (!adc_write(io,s,BAT_CLEAR,1) || !wait_done(io,s,0,start) ||
            !adc_write(io,s,BAT_ADC,ctl|2) || !wait_done(io,s,1,start)) {
            if (s->count && io->ms()-start>=4 &&
                (s->adc_state==BAD_CLEAR_TIMEOUT || s->adc_state==BAD_CONVERT_TIMEOUT)) {
                s->adc_reg=-1;
                break;
            }
            goto restore;
        }
        if (!adc_read(io,s,BAT_DATA,&data)) goto restore;
        data &= 4095;
        unsigned j=i;
        while (j && raw[j-1]>data) { raw[j]=raw[j-1]; --j; }
        raw[j]=data; s->count=i+1;
    }
    result=raw[s->count/2];
    if (s->count%2==0) result=(result+raw[s->count/2-1]+1)/2;
    if (!result || result==4095) { s->adc_state=BAD_CLIPPED; s->adc_reg=BAT_DATA; result=0; }
    else s->adc_state=s->count==7 ? BAD_OK : BAD_PARTIAL;
restore:
    if (owned) {
        int stop=io->write(BAT_ADC,ctl), clear=io->write(BAT_CLEAR,1);
        if (!stop || !clear) {
            s->adc_state=BAD_RESTORE; s->adc_reg=stop ? BAT_CLEAR : BAT_ADC; result=0;
        }
    }
    while (nsave) {
        struct saved *v=&saved[--nsave];
        /* Other clients also use MODULE/CLOCK (RTC, SD...). Restore only
           our bits, never an obsolete copy of the entire shared register. */
        unsigned current;
        if (!io->read(v->reg,&current) || current==0xffff ||
            !io->write(v->reg, ((current & ~v->mask) | (v->value & v->mask)) &
                               (v->reg==BAT_ADC ? ~2u : ~0u))) {
            s->adc_state=BAD_RESTORE; s->adc_reg=(int)v->reg; result=0;
        }
    }
    return result ? (int)result : -1;
}

#ifdef PIOS_BATTERY_PROFILE
static int stock_conversion(int raw)
{
    int result=STOCK_ADC_MV+(raw-STOCK_ADC_ZERO)*STOCK_ADC_NUM/STOCK_ADC_DEN;
    return result>0 ? result : 0;
}
#endif

void battery_sample(const struct battery_io *io, const struct battery_cal *cal,
                    struct battery_sample *s)
{
    *s = (struct battery_sample){-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        BAD_UNSUPPORTED,-1,-1,-1,-1,-1,0,-1,-1,0};
    if (!io) return;
    unsigned x;
    if (io->read(BAT_DETECT, &x) && x != 0xffff) s->present = (x >> 9) & 1;
    if (io->read(BAT_STATUS, &x) && x != 0xffff) {
        s->external = (x >> 2) & 1; s->ready = (x >> 3) & 1;
        s->cv_low = (x >> 4) & 1; s->bat_ov = (x >> 1) & 1; s->ext_ov = x & 1;
    }
    if (io->read(BAT_DROPS, &x) && x != 0xffff) s->drops = x & 0xfff;
    if (s->present != 1) {
        s->adc_state=s->present==0 ? BAD_NOT_PRESENT : BAD_PRESENCE_UNKNOWN;
        return;
    }
    int raw = sample_adc_once(io,s,0,2);
    if (raw<0 && s->adc_state==BAD_CONVERT_TIMEOUT && !s->count &&
        s->adc_reg==BAT_RAW && (s->initial_ctrl==0 || s->initial_ctrl==4) &&
        s->initial_irq==0 && s->initial_raw==0) {
        /* Stock 0x1107c reinitializes on elapsed>1 ms. Unlike stock, allow
           only one retry and only for a block unowned on entry. */
        s->adc_reg=-1; s->last_ctrl=s->last_raw=-1;
        raw=sample_adc_once(io,s,1,2);
    }
    /* A pack removed during the conversion invalidates the voltage. */
    if (!io->read(BAT_DETECT, &x) || x == 0xffff) {
        s->present = -1; s->adc_state=BAD_PRESENCE_UNKNOWN; return;
    }
    if (!(x & (1u << 9))) { s->present = 0; s->adc_state=BAD_NOT_PRESENT; return; }
    s->raw = raw;
    if (!cal || raw < 0) return;
#ifdef PIOS_BATTERY_PROFILE
    /* Board-specific stock 0x2b204 uses signed division toward zero.
       Require the original mirrored reference codes as a consistency check. */
    if (cal->raw_lo != 3008 || cal->raw_hi != 3504) return;
    int mv = stock_conversion(raw);
#else
    int d = (int)(cal->raw_hi - cal->raw_lo);
    int num = (raw - (int)cal->raw_lo) * (int)(cal->mv_hi-cal->mv_lo);
    int mv = (int)cal->mv_lo + (num + (num<0 ? -d/2 : d/2))/d;
#endif
    if (mv < 2000 || mv > 5000) return;
    s->mv = mv;
    /* Terminal voltage rises on external power. A ready charger or a CV
       threshold alone also invalidates the unloaded-voltage assumption. */
    if (!s->external && !s->ready && !s->cv_low && !s->bat_ov && !s->ext_ov &&
        mv >= 2700 && mv <= 4300)
        s->percent = estimated_percent(mv);
}

#ifdef __arm__
#define RD(a) (*(volatile uint32_t *)(uintptr_t)(a))
static int adi_read_bounded(unsigned reg, unsigned *value)
{
    unsigned i;
    for (i=0; i<256 && !(RD(0x82000004)&(1u<<21)); ++i) {}
    if (i==256) return 0;
    RD(0x82000008) = reg;
    for (i=0; i<256; ++i) {
        uint32_t reply = RD(0x8200000c);
        /* The previous address can remain in the reply latch briefly while
           this posted request crosses to ADI. Never accept that value. */
        if ((reply>>31) || (reply>>16) != reg) continue;
        *value = reply & 0xffff;
        return 1;
    }
    return 0;
}

static int adi_write_adc(unsigned reg, unsigned value)
{
    /* No raw register interface: even a caller bug cannot target CHGR/PMU
       policy. Shared enables and reset are only RMW'd for borrowed bits. */
    if (reg != BAT_MODULE && reg != BAT_CLOCK && reg != BAT_ADC &&
        reg != BAT_REFCLK && reg != BAT_RESET && reg != BAT_CH &&
        reg != BAT_DELAY && reg != BAT_CLEAR) return 0;
    unsigned n;
    for (n=0; n<256 && (RD(0x82000004)&(1u<<22)); ++n) {}
    if (n==256) return 0;
    RD(0x82001000u+reg) = value;
    for (n=0; n<256 && !(RD(0x82000004)&(1u<<21)); ++n) {}
    return n<256;
}
extern uint32_t sys_timer_ms(void);
static const struct battery_io physical = {adi_read_bounded, adi_write_adc, sys_timer_ms};
#endif

static void read_sample(struct battery_sample *s)
{
    const struct battery_io *io = NULL;
    const struct battery_cal *cal = NULL;
#ifdef __arm__
    struct battery_cal points;
    if (platform == VITA_BOARD) {
        const volatile uint32_t *map = nv_map();
        if (map) {
            io = &physical;
            if (battery_calibration(map, &points)) cal = &points;
        }
    }
#endif
    battery_sample(io, cal, s);
}

#ifdef __arm__
#include "pios/proc.h"
#include "pios/storage.h"

static struct gauge gauge;
static uint32_t next_sample=5000;

static int gauge_save(unsigned mv)
{
    char buf[6];
    sprintf(buf,"%u\n",mv ? mv : 4200);
    if (!mv) for (unsigned i=0;i<4;i++) buf[i]='0';
    int rc=sd_write_battery_policy(buf,5);
    if (rc) {
        gauge.info.state=BAT_STORAGE;
        gauge.info.remaining=0;
        klog("battery","reference write failed","SD");
        return rc;
    }
    gauge_reference(&gauge,mv);
    if (mv) gauge.info.state=BAT_SAVED;
    klog("battery","reference",mv ? "saved" : "reset");
    return 0;
}

__attribute__((noinline)) int battery_control(unsigned op, struct battery_info *out)
{
    if (platform!=VITA_BOARD) return -ENODEV_;
    if (!gauge.info.full_mv) return -EBUSY_;
    if (op==BAT_GET) {
        *out=gauge.info;
        return 0;
    }
    if (op==BAT_FACTORY) return gauge_save(0);
    if (op!=BAT_CALIBRATE) return -EINVAL_;
    if (gauge.info.state==BAT_SAMPLING && !gauge.automatic) return -EBUSY_;
    gauge_start(&gauge,0);
    next_sample=sys_timer_ms();
    return 0;
}

#ifdef PIOS_NOR_BOOT
static int flash_power;
int battery_flash_ok(void) { return flash_power; }
#endif
__attribute__((noinline)) void battery_tick(void)
{
    if (platform!=VITA_BOARD) return;
    uint32_t now=sys_timer_ms();
    static uint32_t last_monitor;
    static int monitoring;
    int poll=!monitoring || now-last_monitor>=1000;
    int gauge_due=(int32_t)(now-next_sample)>=0;
    if (!poll && !gauge_due) return;
    struct battery_sample s;
    read_sample(&s);
#ifdef PIOS_NOR_BOOT
    flash_power=s.adc_state==BAD_OK && s.present==1 && !s.bat_ov && !s.ext_ov &&
                s.percent>10;
#endif
    if (poll) {
        monitoring=1;
        last_monitor=now;
        /* Independent acquisition, after channel 2 has restored the mux.
           Do not reset a busy ADC or reuse a partial/previous median. */
        int raw4=-1, converted=-1;
        if (s.external==1 && s.ready==1 && s.present==1 && s.adc_state==BAD_OK &&
            !s.bat_ov && !s.ext_ov && sys_timer_ms()-now<4) {
            struct battery_sample ch4={0};
            int raw=sample_adc_once(&physical,&ch4,0,4);
            unsigned status;
            if (raw>0 && ch4.adc_state==BAD_OK &&
                physical.read(BAT_STATUS,&status) && (status&15)==12) {
                raw4=raw;
#ifdef PIOS_BATTERY_PROFILE
                if (s.mv>=0) converted=stock_conversion(raw);
#endif
            }
        }
        charger_observe(&physical,&s,now,raw4,converted);
    }
    if (!gauge_due) return;
    next_sample=now+5000;
    if (!gauge.info.full_mv) {
        char buf[5];
        int n=sd_read_battery_policy(buf,sizeof buf);
        if (n==-EBUSY_) return;
        gauge_reference(&gauge,gauge_parse(buf,n));
    }
    int valid=s.adc_state==BAD_OK && s.percent>=0;
    unsigned mv=gauge_feed(&gauge,now,valid,s.external,s.mv);
    if (mv) gauge_save(mv);
    if (!valid) return;
    unsigned level=s.percent<=5 ? 2 : s.percent<=10 ? 1 : 0;
    if (level>gauge.warning)
        klog("battery","estimate",level==2 ? "critical" : "low");
    if (level>gauge.warning || s.percent>12) gauge.warning=level;
}
#endif

__attribute__((noinline)) unsigned battery_snapshot(char out[BATTERY_TEXT_CAP])
{
    struct battery_sample s;
    read_sample(&s);
#ifdef __arm__
    if (s.percent>=0 && gauge.info.custom) s.percent=gauge_percent(&gauge,s.mv);
#endif

    static const char *const names[] = {"present", "external", "vchg_ready", "cv_low",
        "vbat_ov", "vchg_ov", "drop_count", "adc", "mV", "estimated_pct"};
    int values[] = {s.present,s.external,s.ready,s.cv_low,s.bat_ov,s.ext_ov,
                    s.drops,s.raw,s.mv,s.percent};
    unsigned n = 0;
    for (unsigned i=0; i<sizeof values/sizeof *values; ++i) {
        if (values[i] < 0) n += (unsigned)sprintf(out+n, "%s=unknown\n", names[i]);
        else n += (unsigned)sprintf(out+n, "%s=%u\n", names[i], (unsigned)values[i]);
    }
    static const char *const states[] = {
        "no-pack", "presence-unknown", "unsupported", "busy", "irq-owned", "in-reset",
        "io", "config", "clear-timeout", "conversion-timeout", "restore", "clipped",
        "partial", "ok"
    };
    n += (unsigned)sprintf(out+n,"adc_status=%s\nadc_samples=%u\n",states[s.adc_state],s.count);
    if (s.adc_reg>=0) n += (unsigned)sprintf(out+n,"adc_reg=0x%x\n",(unsigned)s.adc_reg);
    if (s.adc_reg>=0 && s.initial_ctrl>=0)
        n += (unsigned)sprintf(out+n,"adc_initial_ctrl=0x%x\n",(unsigned)s.initial_ctrl);
    if (s.adc_reg>=0 && s.initial_irq>=0)
        n += (unsigned)sprintf(out+n,"adc_initial_irq=0x%x\n",(unsigned)s.initial_irq);
    if (s.adc_reg>=0 && s.initial_raw>=0)
        n += (unsigned)sprintf(out+n,"adc_initial_done=0x%x\n",(unsigned)s.initial_raw);
    if (s.initial_ref>=0)
        n += (unsigned)sprintf(out+n,"adc_ref_was_on=%u\nadc_reset_retry=%u\n",
                               !!(s.initial_ref&0x100),(unsigned)s.retry_reset);
    if (s.adc_reg>=0 && s.last_ctrl>=0)
        n += (unsigned)sprintf(out+n,"adc_last_ctrl=0x%x\n",(unsigned)s.last_ctrl);
    if (s.adc_reg>=0 && s.last_raw>=0)
        n += (unsigned)sprintf(out+n,"adc_last_done=0x%x\n",(unsigned)s.last_raw);
#ifdef __arm__
    if (platform == VITA_BOARD) {
        if (s.mv >= 0) {
#ifdef PIOS_BATTERY_PROFILE
            n += (unsigned)sprintf(out+n,"adc_cal=stock-ram\n");
#else
            n += (unsigned)sprintf(out+n,"adc_cal=nv\n");
#endif
        }
        /* Snapshot only on explicit reads, outside the ADC timing budget. */
        struct charger_regs regs;
        charger_read(&physical,&regs);
        for (unsigned i=0; i<3; ++i) {
            if (regs.ctrl[i]>=0)
                n += (unsigned)sprintf(out+n,"chgr_ctrl%u=0x%x\n",i,(unsigned)regs.ctrl[i]);
            else n += (unsigned)sprintf(out+n,"chgr_ctrl%u=unknown\n",i);
        }
    }
#endif
    return n;
}
