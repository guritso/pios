#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "drivers/power/charger.h"
#include "pios/charger.h"

static unsigned logs;
void klog(const char *a,const char *b,const char *c)
{
    assert(!strcmp(a,"charger") && *b && *c);
    logs++;
}

static int read_ctrl(unsigned reg,unsigned *v)
{
    assert(reg==CHGR_CTRL0 || reg==CHGR_CTRL1 || reg==CHGR_CTRL2);
    *v=reg==CHGR_CTRL0 ? 0x400 : reg==CHGR_CTRL1 ? 14 : 0;
    return 1;
}

int main(void)
{
    struct charge_cycle c={0};
    struct charger_regs r={{0x400,14,2}};
    struct battery_sample b={.present=1,.external=1,.ready=1,.mv=2900,.adc_state=BAD_OK};
    charger_step(&c,&b,&r,0);
    assert(c.phase==CH_PRECHARGE && c.request==CH_START);
    b.mv=4000;
    charger_step(&c,&b,&r,1000);
    assert(c.phase==CH_CC && c.request==CH_CONTINUE);
    for (unsigned i=0;i<20;i++) {
        b.cv_low=i%2;
        charger_step(&c,&b,&r,2000+1000*i);
        assert(c.cv_count==(i+1)/2);
        assert((c.request==CH_STOP)==(i==19));
    }
    assert(c.reason==CR_CV);
    charger_step(&c,&b,&r,23000);
    assert(c.request==CH_STOP && c.cv_count==10);
    r.ctrl[0]|=1;
    b.mv=4161;
    charger_step(&c,&b,&r,24000);
    assert(c.phase==CH_STANDBY && c.request==CH_HOLD);
    b.mv=4160;
    charger_step(&c,&b,&r,25000);
    assert(c.request==CH_RESTART);
    r.ctrl[0]&=~1;
    b.cv_low=0;
    charger_step(&c,&b,&r,26000);
    assert(c.active && !c.cv_count && c.reason==CR_NONE);
    b.bat_ov=1;
    charger_step(&c,&b,&r,27000);
    assert(c.request==CH_STOP && c.phase==CH_OV_BAT && c.reason==CR_OV);
    b.bat_ov=0; b.ext_ov=1;
    charger_step(&c,&b,&r,28000);
    assert(c.phase==CH_OV_INPUT);
    b.ext_ov=0; b.external=0;
    charger_step(&c,&b,&r,29000);
    assert(!c.stopped && !c.active && c.reason==CR_UNPLUG);
    b.external=1;
    unsigned start=UINT32_MAX-4000;
    charger_step(&c,&b,&r,start);
    assert(c.reason==CR_NONE && c.request==CH_START);
    charger_step(&c,&b,&r,start+17999999u);
    assert(c.active);
    charger_step(&c,&b,&r,start+18000000u);
    assert(c.request==CH_STOP && c.reason==CR_TIMEOUT);
    c=(struct charge_cycle){0};
    b.present=0;
    charger_step(&c,&b,&r,0);
    assert(c.request==CH_STOP && c.reason==CR_MISSING);
    c=(struct charge_cycle){0};
    b.present=1; r.ctrl[1]=-1;
    charger_step(&c,&b,&r,0);
    assert(c.phase==CH_UNKNOWN && c.reason==CR_IO);
    struct battery_io io={.read=read_ctrl};
    char buf[CHARGER_TEXT_CAP];
    charger_observe(&io,&b,0,1000,1292);
    charger_observe(&io,&b,1000,1000,1292);
    unsigned before=logs;
    charger_observe(&io,&b,2000,1000,1292);
    assert(logs==before && before);
    assert(charger_snapshot(buf,sizeof buf)<sizeof buf-1);
    assert(strstr(buf,"state=powered\n") && strstr(buf,"trim=16\n"));
    assert(strstr(buf,"adc4=1000\nstock_est_mA=-1\nstock_avg_mA=-1\n"));
    assert(charger_snapshot(buf,4)==3 && !buf[3]);
    puts("Charger observer: phase, interleaved CV, stop, restart, OV, wrap, faults and snapshot OK");
}
