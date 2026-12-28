/* Synthetic ADI bus for failure/restore tests; no metrics from a real phone. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "drivers/power/battery_internal.h"
#include "drivers/mtd/flash_ro.h"
#include "pios/battery.h"

static unsigned regs[0x600], base[0x600], seq[7], samples, writes, ticks;
static unsigned resets, triggers, need_reset;
static int fail_read, fail_write, stuck, removed, expedited, slow_ack, latched_run, changed_clock;
static unsigned ack_polls, delayed_after;
static const struct battery_cal cal = {3008,3504,3600,4200};
static int rd(unsigned r, unsigned *v)
{
    assert(r < 0x600);
    if ((int)r == fail_read) return 0;
    if (r==BAT_RAW && ack_polls && --ack_polls==0) regs[BAT_RAW]&=~1u;
    *v = regs[r];
    if (removed && r == BAT_DETECT && samples) *v = 0;
    return 1;
}
static int wr(unsigned r, unsigned v)
{
    assert(r==BAT_REFCLK || r==BAT_RESET || r==BAT_MODULE || r==BAT_CLOCK || r==BAT_ADC || r==BAT_CH ||
           r==BAT_DELAY || r==BAT_CLEAR);
    ++writes;
    if ((int)r==fail_write) { fail_write=-1; return 0; }
    if (r==BAT_MODULE) assert(((v^base[r])&~0x20u)==0);
    if (r==BAT_CLOCK) assert(((v^regs[r])&~0x60u)==0);
    if (r==BAT_REFCLK) assert(((v^regs[r])&~0x100u)==0);
    if (r==BAT_RESET) {
        assert(((v^regs[r])&~0x20u)==0);
        if (v&0x20) {
            assert(regs[BAT_REFCLK]&0x100 && (regs[BAT_CLOCK]&0x60)==0x60);
            assert(!(regs[BAT_ADC]&~4u) && !regs[BAT_IRQ_EN] && !regs[BAT_RAW]);
            ++resets;
            regs[BAT_ADC]=regs[BAT_CH]=regs[BAT_DELAY]=regs[BAT_RAW]=0;
        } else if (regs[r]&0x20) need_reset=0;
        regs[r]=v;
    } else if (r==BAT_ADC && (v&2)) {
        assert((regs[BAT_MODULE]&0x20) && (regs[BAT_CLOCK]&0x60)==0x60);
        assert((regs[BAT_CH]&0x7f)==0x62 && (v&5)==5 && samples<7);
        assert(regs[BAT_REFCLK]&0x100);
        ++triggers;
        if (!stuck && !need_reset) { regs[BAT_DATA]=seq[samples++]; regs[BAT_RAW]|=1; }
        regs[r]=latched_run ? v : v&~2u;
        if (changed_clock) regs[BAT_CLOCK]|=0x100;
    } else if (r==BAT_CLEAR) {
        assert(v==1); if (slow_ack && regs[BAT_RAW]&1) ack_polls=3; else regs[BAT_RAW]&=~1u;
    }
    else regs[r]=v;
    return 1;
}
static unsigned ms(void) { return expedited || (delayed_after && samples >= delayed_after) ? ticks++ : ticks; }
static const struct battery_io io = {rd,wr,ms};
static void reset(void)
{
    memset(regs,0,sizeof regs);
    regs[BAT_DETECT]=0x200; regs[BAT_DROPS]=0xafed;
    regs[BAT_MODULE]=0x82; regs[BAT_CLOCK]=1; regs[BAT_CH]=0x100;
    regs[BAT_REFCLK]=0x232; /* reset clock policy: crystal output initially off */
    regs[BAT_DELAY]=0x33; ticks=writes=samples=0;
    fail_write=fail_read=-1; stuck=removed=expedited=slow_ack=latched_run=changed_clock=0;
    ack_polls=delayed_after=resets=triggers=need_reset=0;
    unsigned values[]={0,3504,3300,3173,4095,3008,3160};
    memcpy(seq,values,sizeof seq); memcpy(base,regs,sizeof regs);
}
static void restored(void)
{
    unsigned r[]={BAT_MODULE,BAT_CLOCK,BAT_RESET,BAT_REFCLK,BAT_ADC,BAT_CH,BAT_DELAY,BAT_RAW};
    for(unsigned i=0;i<sizeof r/sizeof *r;++i) assert(regs[r[i]]==base[r[i]]);
}
int main(void)
{
    static uint32_t image[FLASH_RO_BYTES/4];
    FILE *f=fopen("backup/leitura1.bin","rb"); assert(f);
    assert(fread(image,1,sizeof image,f)==sizeof image); fclose(f);
    struct battery_cal c;
    assert(battery_calibration(image,&c));
    assert(c.mv_lo==3600 && c.mv_hi==4200 && c.raw_lo==3008 && c.raw_hi==3504);
    image[0x3b8000/4]^=1; assert(!battery_calibration(image,&c)); image[0x3b8000/4]^=1;
    image[0x3bdc80/4]^=1u<<16; assert(!battery_calibration(image,&c));
    image[0x3adc78/4]^=1u<<16; assert(battery_calibration(image,&c) && c.raw_hi==3505);
    image[0x3adc50/4]^=1; assert(!battery_calibration(image,&c));
    assert(!battery_calibration(NULL,&c));

    struct battery_sample s;
    battery_sample(NULL,NULL,&s); assert(s.present<0&&s.raw<0&&s.drops<0);
    char txt[BATTERY_TEXT_CAP]; assert(battery_snapshot(txt)<sizeof txt);
    assert(strstr(txt,"mV=unknown\n") && strstr(txt,"present=unknown\n"));
    reset(); battery_sample(&io,&cal,&s); restored();
    assert(samples==7 && s.count==7 && s.adc_state==BAD_OK &&
           s.present==1 && s.external==0 && s.drops==0xfed);
    assert(s.raw==3173 && s.mv==3800 && s.percent==40);
    assert(s.initial_ref==0x232 && !s.retry_reset && !resets);
    reset(); need_reset=1; base[BAT_ADC]=regs[BAT_ADC]=4; base[BAT_RESET]=regs[BAT_RESET]=0x80;
    battery_sample(&io,&cal,&s); restored();
    assert(resets==1 && s.retry_reset==1 && triggers==8 && s.count==7 && s.raw==3173);
    reset(); base[BAT_REFCLK]=regs[BAT_REFCLK]=0x732;
    battery_sample(&io,&cal,&s); restored(); assert(s.initial_ref==0x732 && !s.retry_reset);

    for(unsigned status=0;status<32;status++){
        reset(); regs[BAT_STATUS]=status; battery_sample(&io,&cal,&s); restored();
        assert(s.external==(int)((status>>2)&1) && s.ready==(int)((status>>3)&1));
        assert(s.cv_low==(int)((status>>4)&1) && s.bat_ov==(int)((status>>1)&1));
        assert(s.ext_ov==(int)(status&1) && s.mv==3800);
        assert(battery_flash_sample_ok(&s)==(status==0 || status==12));
        if (status) assert(s.percent<0);
    }
    reset(); regs[BAT_STATUS]=12; battery_sample(&io,&cal,&s);
    s.mv=3599; assert(!battery_flash_sample_ok(&s));
    s.mv=3600; assert(battery_flash_sample_ok(&s));
    s.mv=4200; assert(battery_flash_sample_ok(&s));
    s.mv=4201; assert(!battery_flash_sample_ok(&s));
    s.mv=3800; s.present=0; assert(!battery_flash_sample_ok(&s));
    s.present=1; s.adc_state=BAD_IO; assert(!battery_flash_sample_ok(&s));
    reset(); battery_sample(&io,&cal,&s);
    s.percent=10; assert(!battery_flash_sample_ok(&s));
    s.percent=11; assert(battery_flash_sample_ok(&s));
    reset(); regs[BAT_DETECT]=0; battery_sample(&io,&cal,&s);
    assert(s.present==0 && s.raw<0 && s.mv<0 && s.percent<0 && writes==0);
    reset(); regs[BAT_DETECT]=regs[BAT_STATUS]=regs[BAT_DROPS]=0xffff;
    battery_sample(&io,&cal,&s); assert(s.present<0&&s.external<0&&s.drops<0&&writes==0);
    reset(); fail_read=BAT_DETECT; battery_sample(&io,&cal,&s); assert(s.present<0&&writes==0);
    reset(); fail_read=BAT_STATUS; battery_sample(&io,&cal,&s); assert(s.external<0&&s.mv==3800&&s.percent<0);
    reset(); battery_sample(&io,NULL,&s); assert(s.raw==3173&&s.mv<0&&s.percent<0);
    unsigned endpoints[]={3008,3504};
    for(unsigned i=0;i<2;i++) {
        reset(); for(unsigned j=0;j<7;j++) seq[j]=endpoints[i];
        battery_sample(&io,&cal,&s); assert(s.mv==(i?4200:3600)); restored();
        reset(); for(unsigned j=0;j<7;j++) seq[j]=i?4095:0;
        battery_sample(&io,&cal,&s); assert(s.raw<0 && s.mv<0); restored();
    }
    reset(); removed=1; battery_sample(&io,&cal,&s); assert(!s.present&&s.raw<0); restored();
    reset(); regs[BAT_ADC]=2; base[BAT_ADC]=2;
    battery_sample(&io,&cal,&s); assert(!samples&&s.raw<0&&s.adc_state==BAD_BUSY); restored();
    reset(); regs[BAT_RAW]=1; regs[BAT_DATA]=1;
    battery_sample(&io,&cal,&s); assert(samples==7&&s.raw==3173&&s.initial_raw==1); restored();
    reset(); regs[BAT_ADC]=2; regs[BAT_RAW]=1; slow_ack=latched_run=1;
    battery_sample(&io,&cal,&s); assert(samples==7&&s.raw==3173&&s.initial_ctrl==2);
    assert(regs[BAT_ADC]==0); /* command strobe was not replayed */
    reset(); regs[BAT_IRQ_EN]=1; regs[BAT_RAW]=1; base[BAT_RAW]=1;
    battery_sample(&io,&cal,&s); assert(!samples&&s.raw<0&&s.adc_state==BAD_IRQ_OWNER); restored();
    reset(); regs[BAT_RESET]=0x20; battery_sample(&io,&cal,&s);
    assert(writes==0&&s.raw<0&&s.adc_state==BAD_HELD_RESET);
    reset(); stuck=1; battery_sample(&io,&cal,&s);
    assert(triggers==2&&!samples&&resets==1&&s.raw<0&&s.adc_state==BAD_CONVERT_TIMEOUT);
    assert(s.last_ctrl>=0&&s.last_raw==0&&s.count==0); restored();
    reset(); stuck=1; base[BAT_ADC]=regs[BAT_ADC]=5;
    battery_sample(&io,&cal,&s); assert(triggers==1 && !resets && s.raw<0); restored();
    reset(); stuck=1; regs[BAT_IRQ_EN]=2;
    battery_sample(&io,&cal,&s); assert(triggers==1 && !resets && regs[BAT_IRQ_EN]==2); restored();
    reset(); stuck=1; base[BAT_RAW]=regs[BAT_RAW]=2;
    battery_sample(&io,&cal,&s); assert(triggers==1 && !resets); restored();
    reset(); need_reset=1; fail_write=BAT_RESET;
    battery_sample(&io,&cal,&s); assert(s.raw<0&&regs[BAT_RESET]==0&&!resets); restored();
    reset(); expedited=1; battery_sample(&io,&cal,&s);
    assert(samples<7 && ((s.adc_state==BAD_PARTIAL && s.count>0) || s.raw<0)); restored();
    reset(); delayed_after=3; battery_sample(&io,&cal,&s);
    assert(s.count>=3&&s.count<7&&s.raw>0&&s.adc_state==BAD_PARTIAL); restored();
    reset(); changed_clock=1; battery_sample(&io,&cal,&s);
    assert(regs[BAT_CLOCK]==(base[BAT_CLOCK]|0x100)&&s.raw==3173);
    unsigned writable[]={BAT_REFCLK,BAT_MODULE,BAT_CLOCK,BAT_ADC,BAT_CH,BAT_DELAY,BAT_CLEAR};
    for(unsigned i=0;i<sizeof writable/sizeof *writable;i++) {
        reset(); fail_write=(int)writable[i]; battery_sample(&io,&cal,&s);
        assert(s.raw<0); restored();
    }
    puts("Battery: stock NV copies + simulated clock, conversion, presence, all flags, failures, restoration OK");
    return 0;
}
