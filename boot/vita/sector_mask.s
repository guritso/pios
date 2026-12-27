.syntax unified
.arch armv5te
.arm
.text
.global sector_masked
.type sector_masked,%function
sector_masked:
    push {r4,lr}
    mrs r4,cpsr
    orr r1,r4,#0xc0
    msr cpsr_c,r1
    bl sector_trial
    msr cpsr_c,r4
    pop {r4,pc}

.global trial_invalidate
.type trial_invalidate,%function
trial_invalidate:
    mov r0,#0x10000000
    add r1,r0,#0x400000
1:  mcr p15,0,r0,c7,c6,1
    add r0,r0,#32
    cmp r0,r1
    blo 1b
    bx lr
