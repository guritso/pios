/* Stock-confirmed audio boot prerequisite, only SC6531E factory-identified Vita.
 * Source: local stock flash boot trace and SC6531E PDF §13.1.1.3–5,
 * .31, .50, .72, .78; independent same-chip physical speaker result
 * https://github.com/kahurangitama/losos/blob/main/docs/AUDIO.md.
 * No RF, PA, audio gain, charger, efuse program, DSP, flash writes.
 * Do not copy full peer-board PMU words. Retain factory flags and trims.
 * Once per boot before proc_init; no automatic retries or lowering DCXO.
 */
static const uint32_t pmu_addr[7]={
    0x82001408u,0x8200140cu,0x82001410u,0x82001534u,
    0x8200151cu,0x820014c4u,0x82001478u
};
static const uint16_t pmu_mask[7]={
    0x00bfu,0x00e7u,0x000eu,0x0300u,0x0020u,0x4000u,0x00ffu
};
static const uint16_t pmu_target[7]={
    0x00bfu,0x00e7u,0x000eu,0x0100u,0x0020u,0x4000u,0x004bu
};
#define PMU_WDG_CTRL 0x82001048u
static int pmu_watchdog_valid(uint32_t mode)
{
#ifdef PIOS_NOR_BOOT
    /* The loader owns the 60-second boot trial. Preserve its reset mode. */
    if ((*(volatile uint32_t *)0x143b0000u & ~1u)==0x56414232u) return mode==14;
#endif
    return !(mode&0xbu);
}
static int pmu_read_stable(uint32_t addr,uint32_t *v)
{
    uint32_t a,b;
    if(!read_reg(addr,&a)||!read_reg(addr,&b)||a!=b)return 0;
    *v=b;return 1;
}
static int pmu_stop(unsigned error,uint32_t addr)
{
    audio_pmu_boot.error=error;
    audio_pmu_boot.failed_addr=addr;
    audio_pmu_boot.state=3;
    return 0;
}
static int pmu_capture(int after)
{
    unsigned valid=0;
    for(unsigned i=0;i<7;++i){
        uint32_t v;
        if(!pmu_read_stable(pmu_addr[i],&v))continue;
        if(after)audio_pmu_boot.after[i]=(uint16_t)v;
        else audio_pmu_boot.before[i]=(uint16_t)v;
        valid|=1u<<i;
    }
    if(after)audio_pmu_boot.valid_after=valid;
    else audio_pmu_boot.valid_before=valid;
    return valid==0x7fu;
}
/* Each write is preceded and followed by exact, stable readback. Only
 * permitted field bits are written, and no write if already correct.
 * CLK32KLESS_CTRL0 has W1C [10:8]: never echo ones into these. Preflight
 * restricts this word to 0/20 plus RO flags, no RC-source/sleep changes
 * outside the documented stock bit5. */
static int pmu_set(unsigned i,uint32_t mask,uint32_t value,uint32_t expected)
{
    uint32_t a=pmu_addr[i],old,check;
    if((mask&~pmu_mask[i])||!pmu_read_stable(a,&old)||old!=expected)
        return pmu_stop(5,a);
    uint32_t next=(old&~mask)|(value&mask);
    if(i==4)next&=~0x700u; /* do not clear status/counters */
    if(next==old)return 1;
    ++audio_pmu_boot.writes;
    if(!write_reg(a,next)||!pmu_read_stable(a,&check)||check!=next)
        return pmu_stop(6,a);
    audio_pmu_boot.after[i]=(uint16_t)check;
    return 1;
}
static int pmu_elapsed_2ms(void)
{
    /* SDK raw hardware millisecond timer already started. Bounded even
       if a shared oscillator change stalls the timer. */
    uint32_t start=HW_TIME();
    for(unsigned i=0;i<100000u;++i)
        if(HW_TIME()-start>=2u)return 1;
    return pmu_stop(7,pmu_addr[6]);
}
__attribute__((used,noinline)) static void boot_pmu_run(void)
{
    if(audio_pmu_boot.state)return;
    audio_pmu_boot.state=1;
    if(!supported_board()){pmu_stop(1,0);return;}
    if(!pmu_capture(0)){pmu_stop(2,0);goto finish;}
    const uint16_t *b=audio_pmu_boot.before;
    uint32_t out,mix,wdg;
    /* No rail changes under an already active codec or output. No
       efuse-operation while its APB clock is gated off by SDK. */
    if(!pmu_read_stable(0x8200139c,&out)||!pmu_read_stable(0x820013a0,&mix)||
       (out&0x3801u)||(mix&0x1823u)||
       (READ32(APB+0xa8)&(1u<<27))||
       (READ32(VBC+0x18)&0xf800u)||(READ32(DAC)&0xfu)){
        pmu_stop(3,0x820013a0u);goto finish;
    }
    /* DCXO cold default=3C (1.8 V), stock maximum=4B (1.95 V).
       Allow already-warm values from a previous stock boot, no lowering.
       Exact stock XTL wait cycles 32h; preserve all other fields.
       Never change RC32K source/enable, force-audio-clock, external
       oscillator selects, backup battery voltage, trims or PA. */
    if((b[0]&~0xffu)||(b[1]&~0xe7u)||(b[2]&~0x1fu)||
       (b[3]&0xffu)!=0x32u||(b[3]&~0x8fFFu)||
       (b[4]&~0x6020u)||(b[5]&~0x70ffu)||
       b[6]<0x3cu||b[6]>0x4bu||
       (!!(b[0]&4u)!=!!(b[2]&4u))){
        pmu_stop(4,0);goto finish;
    }
    /* Watchdog gates included in stock group. No WDG control writes.
       Require idle before enabling and again after the APB gate, before
       opening its RTC clock. Cold reset WDG_RUN=0 (§5.13.5.2.3). */
    if(!pmu_read_stable(PMU_WDG_CTRL,&wdg)||!pmu_watchdog_valid(wdg)){
        pmu_stop(8,PMU_WDG_CTRL);goto finish;
    }
    audio_pmu_boot.watchdog_before=wdg;
    if(!pmu_set(0,pmu_mask[0],pmu_target[0],b[0]))goto finish;
    if(!pmu_read_stable(PMU_WDG_CTRL,&wdg)||!pmu_watchdog_valid(wdg)){
        pmu_stop(8,PMU_WDG_CTRL);goto finish;
    }
    audio_pmu_boot.watchdog_after=wdg;
    if(!pmu_set(1,pmu_mask[1],pmu_target[1],b[1])||
       !pmu_set(2,pmu_mask[2],pmu_target[2],b[2])||
       !pmu_set(3,pmu_mask[3],pmu_target[3],b[3])||
       !pmu_set(4,pmu_mask[4],pmu_target[4],b[4])||
       !pmu_set(5,pmu_mask[5],pmu_target[5],b[5]))goto finish;
    /* RMW off-switch [14] only at 14C4; preserve VBATBK_V and trims.
       No write to programming supply ON, never touch efuse array. */
    for(uint32_t v=b[6];v<0x4bu;++v){
        if(!pmu_set(6,0xffu,v+1,v))goto finish;
        ++audio_pmu_boot.ramp;
        if(!pmu_elapsed_2ms())goto finish;
    }
    if(!pmu_capture(1)){pmu_stop(2,0);goto finish;}
    for(unsigned i=0;i<7;++i){
        if((audio_pmu_boot.after[i]&pmu_mask[i])!=pmu_target[i]||
           ((audio_pmu_boot.before[i]^audio_pmu_boot.after[i])&~pmu_mask[i])){
            pmu_stop(6,pmu_addr[i]);goto finish;
        }
    }
    if(!pmu_read_stable(PMU_WDG_CTRL,&wdg)||!pmu_watchdog_valid(wdg)){
        pmu_stop(8,PMU_WDG_CTRL);goto finish;
    }
    audio_pmu_boot.watchdog_after=wdg;
    audio_pmu_boot.state=2;
finish:
    if(audio_pmu_boot.state!=2)pmu_capture(1);
    /* Successful monotonic writes are within exactly the stock field
       values. On failure no further writes, no lowering a shared rail
       or rollback to uncertain oscillator state. Audio startup blocked;
       cached STOP/readback available without another probe. */
}
void audio_boot_pmu_init(void)
{
    boot_pmu_run();
    char report[400];
    audio_pmu_boot_report(report,sizeof report);
    printf("%s",report);
    fflush(stdout);
}
