.syntax unified
.arm
.text
.global __sync_synchronize
.type __sync_synchronize,%function
__sync_synchronize:
    mov r0,#0
    mcr p15,0,r0,c7,c10,4
    bx lr

.global __aeabi_uread4
.type __aeabi_uread4,%function
__aeabi_uread4:
    ldrb r1,[r0]
    ldrb r2,[r0,#1]
    orr r1,r1,r2,lsl #8
    ldrb r2,[r0,#2]
    orr r1,r1,r2,lsl #16
    ldrb r0,[r0,#3]
    orr r0,r1,r0,lsl #24
    bx lr

.global __aeabi_uwrite4
.type __aeabi_uwrite4,%function
__aeabi_uwrite4:
    strb r0,[r1]
    lsr r2,r0,#8
    strb r2,[r1,#1]
    lsr r2,r0,#16
    strb r2,[r1,#2]
    lsr r2,r0,#24
    strb r2,[r1,#3]
    bx lr
