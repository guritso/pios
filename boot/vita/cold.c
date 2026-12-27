#include "board.h"
#define MEM4 REG32
#define MEM_REMAP 1u
#define DELAY(n) do { for (unsigned i=0;i<(n);i++) __asm__ volatile("nop"); } while(0);
#include "vendor/fpdoom/fpdoom/init_sc6531e.h"

extern uint32_t __stage[], __stage_end[], __stage_src[], __zero[], __zero_end[];
extern void stage(void);
static void stop(void) { for(;;) __asm__ volatile("nop"); }

/* This entire translation unit executes from IRAM while changing mapping. */
void cold(void)
{
    if (REG32(0x8b00035c)!=0x36320000 || REG32(0x8b000360)!=0x53433635 ||
        REG32(0x8b000364)!=1) stop();
    REG32(0x205000e0)|=1;
    __asm__ volatile("mov r0,#0; mcr p15,0,r0,c7,c10,4" ::: "r0","memory");
    if (!(REG32(0x205000e0)&1)) stop();
    REG32(0x8b0001a0)|=7u<<19;
    init_sc6531e();
    REG32(0x205000b4)|=0x30000000;
    /* Detect a mirrored 2 MiB part before copying executable code. */
    REG32(KERNEL_BASE)=0x55aa55aa;
    REG32(KERNEL_BASE+0x200000)=0xaa55aa55;
    if(REG32(KERNEL_BASE)!=0x55aa55aa || REG32(KERNEL_BASE+0x200000)!=0xaa55aa55) stop();
    const volatile uint32_t *src=(void *)(NOR_MAP+(uintptr_t)__stage_src);
    for(uint32_t *p=__stage;p<__stage_end;p++) *p=*src++;
    for(uint32_t *p=__zero;p<__zero_end;p++) *p=0;
    __asm__ volatile("ldr sp,=0x14280000; ldr pc,=stage" ::: "memory");
    __builtin_unreachable();
}
