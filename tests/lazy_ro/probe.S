.section .text.probes,"ax",%progbits
.thumb
.balign 4096
.global probes
probes:
.set v,0
.rept 300
    movs r0,#(v&255)
    bx lr
    .space 4092,(v&255)
    .set v,v+1
.endr
