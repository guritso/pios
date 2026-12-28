/* Read-only charger calibration, SC6531EFM_AB only. Stock 0xa04a / 0x2e096,
 * fpdoom efuse.h. No program command, data write or programming rail. */
#include <stdint.h>
#include "pios/charger.h"
extern uint32_t sys_timer_ms(void);
#define TR_MMIO(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define TR_EFS(o) TR_MMIO(0x82002000u+(o))
static int trim_rail_off(void)
{
    for(unsigned i=0;i<256;i++) {
        if (!(TR_MMIO(0x82000004)&(1u<<21))) continue;
        TR_MMIO(0x82000008)=0x4c4;
        for(unsigned j=0;j<256;j++) {
            unsigned v=TR_MMIO(0x8200000c);
            if ((v>>16)==0x4c4)
                return (v&0xffff)!=0xffff && (v&0x4000);
        }
        break;
    }
    return 0;
}


static int trim_once(void)
{
    const unsigned gate=1u<<27, reset=1u<<22;
    if (!trim_rail_off() || (TR_MMIO(0x8b0000a8)&gate)) return -1;
    TR_MMIO(0x8b0010a8)=gate;
    if (!(TR_MMIO(0x8b0000a8)&gate)) {
        TR_MMIO(0x8b0020a8)=gate;
        return -2;
    }
    TR_MMIO(0x8b001068)=reset;
    for (volatile unsigned i=0;i<100;i++) {}
    TR_MMIO(0x8b002068)=reset;
    int rc=-3;
    unsigned cfg=TR_EFS(0x10);
    unsigned trim_status=TR_EFS(0x14);
    /* Bits 0..2 are busy indicators (stock 0x2ddd4). Do not
       reject unrelated latched status, or change pre-enabled read bits. */
    if (cfg&0x40000000u) goto off;
    if (trim_status&7) { rc=-10; goto off; }
    TR_EFS(0x10)=cfg|0x20000000u;
    TR_EFS(0x10)=cfg|0x30000000u;
    TR_EFS(0x10)=cfg|0xb0000000u;
    unsigned t=sys_timer_ms();
    rc=-4;
    for (unsigned i=0;i<200000;i++) {
        if (sys_timer_ms()-t<2) continue;
        if (!trim_rail_off() || (TR_EFS(0x14)&7)) break;
        TR_EFS(8)=0x00030003u;
        if ((TR_EFS(8)&0xf000fu)!=0x30003u) break;
        TR_EFS(0xc)=2; /* Literal READ only. Never RMW a command. */
        t=sys_timer_ms();
        rc=-5;
        for (unsigned j=0;j<200000 && sys_timer_ms()-t<=2;j++) {
            if (TR_EFS(0x14)&2) continue;
            uint32_t data=TR_EFS(0);
            if (data!=0xffffffffu && (data&63)) rc=(int)(data&63);
            else rc=-6;
            break;
        }
        break;
    }
    TR_EFS(0x10)=cfg|0xa0000000u;
    TR_EFS(0x10)=cfg|0x20000000u;
    TR_EFS(0x10)=cfg;
off:
    TR_MMIO(0x8b0020a8)=gate;
    if ((TR_MMIO(0x8b0000a8)&gate) || !trim_rail_off()) return -7;
    return rc;
}

__attribute__((noinline,used)) static int charger_trim_probe(unsigned chip)
{
    if (chip!=0x65620001u) return -8;
    int first=trim_once();
    if (first<0) return first;
    int second=trim_once();
    return second<0 ? second : second==first ? first : -9;
}
#undef TR_EFS
#undef TR_MMIO

static int boot_trim;
int charger_factory_trim(void)
{
    return boot_trim;
}

__attribute__((noinline)) int charger_trim_init(unsigned chip)
{
    if (!boot_trim) boot_trim=charger_trim_probe(chip);
    return boot_trim;
}
