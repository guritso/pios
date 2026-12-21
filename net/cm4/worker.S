.syntax unified
.cpu cortex-m4
.thumb
.text
.global worker
.thumb_func
worker:
    /* r0 raw sum, r1 shared page, r4 slot size, r0-r7 saved by caller.
     * Only classify a complete prefix at slot byte zero. */
    ldrb r6,[r1,#9]
    cmp r6,#128
    blo skip
    strb r6,[r1,#8]
    str r0,[r1,#4]
    movs r7,#0
    cmp r4,#32
    blo publish
    ldr r3,slot
    ldrb r2,[r3]
    cmp r2,#2
    bne publish
    ldrb r2,[r3,#2]
    ands r2,#0x30
    cmp r2,#0x20
    bne publish
    ldrb r2,[r3,#8]
    cbnz r2, encoding
    ldrb r2,[r3,#7]
    cmp r2,#64
    blo publish
encoding:
    ldrb r2,[r3,#9]
    movs r5,#24
    cbz r2, ipv4
    movs r5,#12
    cmp r2,#2
    beq ipv4
    subs r2,#3
    cmp r2,#1
    bhi publish
    movs r5,#18
ipv4:
    adds r2,r5,#0
    adds r2,#20
    cmp r4,r2
    blo publish
    adds r3,r5
    ldrh r2,[r3,#0]
    uxtb r2,r2
    cmp r2,#0x45
    bne publish
    ldrh r2,[r3,#-2]
    cmp r2,#8
    bne publish
    /* Offset divided into the three possible BNEP layouts. */
    movs r7,#1
    cmp r5,#18
    it eq
    moveq r7,#2
    cmp r5,#24
    it eq
    moveq r7,#3
    orr r4,r4,r7,lsl #12
    movs r6,#10
    movs r0,#0
sum_ip:
    ldrh r2,[r3],#2
    adds r0,r2
    subs r6,#1
    bne sum_ip
    uxth r2,r0
    add r2,r2,r0,lsr #16
    movs r7,#4
    movw r6,#65535
    cmp r2,r6
    bne publish
    ldrb r2,[r3,#-11]
    movs r7,#3
    cmp r2,#6
    it eq
    moveq r7,#1
    cmp r2,#1
    it eq
    moveq r7,#2
publish:
    orr r4,r4,r7,lsl #9
    strh r4,[r1,#2]
    dmb
skip:
    pop {r0-r7}
    ldr pc,original
.balign 4
slot: .word 0x301005f4
original: .word 0x1002c575
