/* Append to link-v1/worker.S. The original pre-sleep callback remains
 * responsible for sleep and radio work. No pointer comes from ARM9. */
.org 192
.global service
.thumb_func
service:
    push {r0-r7}
    mrs r0,primask
    mrs r1,basepri
    orrs r0,r1
    mrs r1,faultmask
    orrs r0,r1
    mrs r1,ipsr
    orrs r0,r1
    bne resume
    ldr r1,mail
    ldr r2,[r1,#4]
    ldr r3,magic
    cmp r2,r3
    bne resume
    ldr r2,[r1]             /* request ID */
    cbz r2,resume
    ldr r3,[r1,#96]         /* completed ID */
    cmp r2,r3
    beq resume
    dmb
    ldr r3,[r1,#32]         /* v1 opcode */
    ldr r4,[r1,#36]         /* byte count */
    cmp r3,#0x26
    beq udp
    cmp r3,#0x25
    beq udp
    cmp r3,#0x24
    beq udp
    cmp r3,#0x13
    bne invalid
    cmp r4,#8
    bne invalid
    /* ICMP Echo Request: type 8, code 0, checksum, two opaque words. */
    movs r0,#8
    add r5,r1,#40
    movs r6,#4
1:  ldrh r7,[r5],#2
    adds r0,r7
    subs r6,#1
    bne 1b
    uxth r5,r0
    add r0,r5,r0,lsr #16
    uxth r5,r0
    add r0,r5,r0,lsr #16
    mvns r0,r0
    lsls r0,r0,#16
    adds r0,#8
    movs r3,#0
    b complete
invalid:
    movs r3,#1
complete:
    str r0,[r1,#100]
    str r3,[r1,#104]
publish_reply:
    dmb
    str r2,[r1,#96]
    dmb
resume:
    pop {r0-r7}
    ldr pc,stock_idle
.balign 4
mail: .word 0x30100520
magic: .word 0x31435052
stock_idle: .word 0x10027139

udp:
    push {r1,r2,r12,lr}
    mov r4,sp
    ldr r0,stack_top
    mov sp,r0
    mov r0,r1
    cmp r3,#0x26
    bne 1f
    bl control
    b 3f
1:  cmp r3,#0x25
    bne 2f
    bl stack_step
    b 3f
2:  bl dispatch
3:
    mov sp,r4
    pop {r1,r2,r12,lr}
    str r0,[r1,#100]
    b publish_reply

.balign 4
stack_top: .word 0x1004c000
