.syntax unified
.arch armv5te
.arm
.text
.global confirm_masked
.type confirm_masked,%function
confirm_masked:
    push {r4,lr}
    mrs r4,cpsr
    orr r1,r4,#0xc0
    msr cpsr_c,r1
    bl confirm_page
    msr cpsr_c,r4
    pop {r4,pc}
.global invalidate_marker
.type invalidate_marker,%function
invalidate_marker:
    add r1,r0,#512
1:  mcr p15,0,r0,c7,c6,1
    add r0,r0,#32
    cmp r0,r1
    blo 1b
    bx lr

.global install_masked
.type install_masked,%function
install_masked:
    push {r4,lr}
    mrs r4,cpsr
    orr r3,r4,#0xc0
    msr cpsr_c,r3
    bl install_staged
    msr cpsr_c,r4
    pop {r4,pc}
