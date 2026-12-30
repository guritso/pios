#include "board.h"
#include "early_adi.h"
#define MEM4 REG32
#define MEM_REMAP 1u
#define DELAY(n) do { for (unsigned i=0;i<(n);i++) __asm__ volatile("nop"); } while(0);
/* Use the individual SDK stages in stock boot order. */
static void init_sc6531e(void) __attribute__((unused));
#include "vendor/fpdoom/fpdoom/init_sc6531e.h"

/* SC6531E §13.1.1.94. ARM starts before PBINT completes its one-second
 * qualification. Take over only a debounced, still unqualified power key.
 * The lower 15 bits are read-only. Leave charger, RTC and long reset alone.
 * An ADI failure leaves hardware qualification in effect. */
static void accept_power_key(void)
{
    const uint32_t source=0x82001574u;
    enum { PBINT=1u, KEY_LATCHED=2u, FORCE_ON=1u<<15 };
    uint32_t flags;
    if(!adi_read16(source,&flags) &&
       (flags & (FORCE_ON|KEY_LATCHED|PBINT))==PBINT)
        adi_write16(source,FORCE_ON);
}

extern uint32_t __stage[], __stage_end[], __stage_src[], __zero[], __zero_end[];
extern void stage(void);
static void stop(void) { for(;;) __asm__ volatile("nop"); }

/* This entire translation unit executes from IRAM while changing mapping. */
void cold(void)
{
    if (REG32(0x8b00035c)!=0x36320000 || REG32(0x8b000360)!=0x53433635 ||
        REG32(0x8b000364)!=1) stop();
    /* Match stock's prerequisite order, rather than assuming the USB FDL
       configured the analog bus or the first NOR chip's end address.
       SFC_CS1_START is write-only on the observed hardware. */
    sc6531e_init_adi();
    accept_power_key();
    REG32(0x20a00200)=4;
    REG32(0x205000e0)|=1;
    __asm__ volatile("mov r0,#0; mcr p15,0,r0,c7,c10,4" ::: "r0","memory");
    if (!(REG32(0x205000e0)&1)) stop();
    sc6531e_init_freq();
    sc6531e_init_smc();
    REG32(0x205000b4)|=0x30000000;
    /* Detect a mirrored 2 MiB part before copying executable code. */
    REG32(KERNEL_BASE)=0x55aa55aa;
    REG32(KERNEL_BASE+0x200000)=0xaa55aa55;
    if(REG32(KERNEL_BASE)!=0x55aa55aa || REG32(KERNEL_BASE+0x200000)!=0xaa55aa55) stop();
    const volatile uint32_t *src=(void *)(NOR_MAP+(uintptr_t)__stage_src);
    /* The linker pads the stage to a whole four-word group. Keep the
     * NOR reads ordered and amortize the loop branch over 16 bytes. */
    for(uint32_t *p=__stage;p<__stage_end;p+=4,src+=4){
        p[0]=src[0]; p[1]=src[1]; p[2]=src[2]; p[3]=src[3];
    }
    for(uint32_t *p=__zero;p<__zero_end;p++) *p=0;
    /* Finish the copy before fetching from PSRAM. Keep data uncached
     * for NOR status and marker reads. The kernel invalidates I-cache
     * again on handoff, before executing the freshly copied image. */
    __asm__ volatile(
        "mov r0,#0\n"
        "mcr p15,0,r0,c7,c10,4\n"
        "mcr p15,0,r0,c7,c5,0\n"
        "mrc p15,0,r0,c1,c0,0\n"
        "orr r0,r0,#0x1000\n"
        "mcr p15,0,r0,c1,c0,0\n"
        "ldr sp,=0x14280000\n"
        "ldr pc,=stage" ::: "r0","memory");
    __builtin_unreachable();
}
