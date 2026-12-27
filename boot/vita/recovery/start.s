.syntax unified
.arch armv5te
.arm
.section .start,"ax"
.global _start
_start:
    msr cpsr_c,#0xd3
    mov r0,#0
    mcr p15,0,r0,c7,c5,0
    mrc p15,0,r1,c1,c0,0
    bic r1,r1,#5
    orr r1,r1,#0x1000
    mcr p15,0,r1,c1,c0,0
    ldr sp,=0x143c0000
    ldr r0,=__bss_start
    ldr r2,=__bss_end
    mov r1,#0
1:  cmp r0,r2
    strlo r1,[r0],#4
    blo 1b
    ldr pc,=probe_main
.ltorg
