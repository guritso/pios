.syntax unified
.cpu cortex-m4
.thumb
.section .text.entry,"ax",%progbits
.global idle
.thumb_func
idle:
    push {r0-r4, lr}
    mrs r0, primask
    mrs r1, basepri
    orrs r0, r1
    mrs r1, ipsr
    orrs r0, r1
    mrs r1, faultmask
    orrs r0, r1
    bne 1f
    bl service
1:
    pop.w {r0-r4, lr}
    ldr pc, =0x10027139
.ltorg
