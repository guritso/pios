/* ARM EABI division shims for the freestanding game. User runtime supplies uidiv. */
.syntax unified
.thumb
.text
.thumb_func
.global __aeabi_idiv
__aeabi_idiv:
    push {r4,lr}
    movs r4,r0
    eors r4,r1
    cmp r0,#0
    bge 1f
    rsbs r0,r0,#0
1:  cmp r1,#0
    bge 2f
    rsbs r1,r1,#0
2:  bl __aeabi_uidiv
    cmp r4,#0
    bge 3f
    rsbs r0,r0,#0
3:  pop {r4,pc}
.thumb_func
.global __aeabi_uidivmod
__aeabi_uidivmod:
    push {r0-r2,lr}
    bl __aeabi_uidiv
    pop {r1-r3}
    movs r3,r0
    muls r3,r2
    subs r1,r1,r3
    pop {pc}
