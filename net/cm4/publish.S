.syntax unified
.thumb
.cpu cortex-m4
.text
.balign 4
.hword 0
.global publish
.thumb_func
publish:
    ldr r0, [pc, #0x120]  /* original pointer at 1000cdf0 */
    ldr r0, [r0,#24]
    add.w r1,r0,#0x320
    movw r2,#0x3731
    strh r2,[r1,#2]
    ldr r2,version
    str r2,[r1,#4]
    movs r2,#0x34
    strh r2,[r1,#8]
    movs r2,#1
    b.n ready
.balign 4
version: .word 0x2e37342e
.global probe
.thumb_func
probe:
    push {r0-r7}
    mrs r0, primask
    mrs r1, basepri
    orrs r0, r1
    ldr r1, entry
    bx r1
entry: .word 0xe5
ready:
    strb r2,[r1]
