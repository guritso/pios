.syntax unified
.arch armv5te
.arm
.section .entry,"ax"
.global packed_entry
packed_entry:
    @ NOR loader has authenticated all bytes at 0x14000000. Relocate
    @ the stub and its input below the old stage, without using its stack.
    mov r0,#0x14000000
    ldr r1,=packed_entry
    ldr r2,=__packed_end
1:  ldmia r0!,{r3-r6}
    stmia r1!,{r3-r6}
    cmp r1,r2
    blo 1b
    mov r0,#0
    mcr p15,0,r0,c7,c10,4
    mcr p15,0,r0,c7,c5,0
    ldr sp,=0x14360000
    ldr pc,=relocated
.ltorg
relocated:
    bl unpack
    cmp r0,#0
    beq packed_failure
    mov r0,#0
    mcr p15,0,r0,c7,c10,4
    mcr p15,0,r0,c7,c5,0
    ldr pc,=0x14000000
.global packed_failure
packed_failure:
    @ Never jump to a partial kernel. Trial watchdog owns rollback.
    b packed_failure
.ltorg
