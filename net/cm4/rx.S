.syntax unified
.cpu cortex-m4
.thumb
.text
.global rx, reduce
.thumb_func
rx:
    mrs r1, faultmask
    orrs r0, r1
    mrs r1, ipsr
    orrs r0, r1
    cbnz r0, done
    ldr r1, page
    ldrb r2, [r1,#9]
    cbz r2, done
    ldr r4, [sp]
    cmp r4, #500
    bhi done
    ldr r3, slot
    lsrs r5, r4, #1
    cbz r5, tail
reduce:
1:  ldrh r6, [r3], #2
    adds r0, r6
    subs r5, #1
    bne 1b
tail:
    lsls r2, r4, #31
    beq publish_sum
    ldrb r6, [r3]
    adds r0, r6
publish_sum:
    ldr pc, extension
done:
    pop {r0-r7}
    ldr pc, original
.balign 4
page: .word 0x50000320
slot: .word 0x301005f4
original: .word 0x1002c575
extension: .word 0x1003c001
.org 80
