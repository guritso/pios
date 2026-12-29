.syntax unified
.arch armv5te
.arm
.section .reset,"ax"
.global vita_reset
vita_reset:
#ifdef PIOS_NOR_V2
#include "layout2.h"
    b 9f
    .word V2_TAG, V2_BASE, V2_BANK, V2_NV
9:
#endif
    msr cpsr_c, #0xd3
    mov r0,#0
    mcr p15,0,r0,c7,c5,0
    mrc p15,0,r1,c1,c0,0
    bic r1,r1,#5
    bic r1,r1,#0x1000
    mcr p15,0,r1,c1,c0,0
    /* The mask ROM has already used low IRAM. Do not depend on the
       upper ARM/DSP banks being enabled by the USB download path. */
    ldr sp,=0x40002000
    ldr r4,=0x8b0001a0
    ldr r5,[r4]
    orr r5,r5,#(7<<19)
    str r5,[r4]
    mcr p15,0,r0,c7,c10,4
    ldr r5,[r4]
    and r5,r5,#(7<<19)
    cmp r5,#(7<<19)
    bne 2f
    ldr r0,=__cold_src
    ldr r1,=__cold
    ldr r2,=__cold_end
1:  ldr r3,[r0],#4
    str r3,[r1],#4
    cmp r1,r2
    blo 1b
    ldr pc,=cold
2:  b 2b
.ltorg

.section .handoff,"ax"
.global jump_kernel
jump_kernel:
    mov r0,#0
    mcr p15,0,r0,c7,c10,4
    mcr p15,0,r0,c7,c5,0
    @ The taken branch refills the ARM926 pipeline. Do not issue the
    @ c7,c5,4 here. The VITA stopped before the next trace marker.
    ldr pc,=0x14000000
.ltorg
