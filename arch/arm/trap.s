@ -*- tab-width: 8 -*-
	.arch armv5te
	.syntax unified

.macro CODE32_FN name
	.section .text.\name, "ax", %progbits
	.p2align 2
	.code 32
	.type \name, %function
	.global \name
\name:
.endm

	.section .bss.exc_tmp, "aw", %nobits
	.p2align 2
exc_tmp:
	.space 28

	.section .bss.sched_ctx, "aw", %nobits
	.p2align 2
	.global sched_ctx
sched_ctx:
	.space 44

	.section .rodata.pios_vectors, "a", %progbits
	.p2align 2
	.code 32
	.global pios_vectors, pios_vectors_end
pios_vectors:
	ldr	pc, 1f + 0	@ reset
	ldr	pc, 1f + 4	@ undef
	ldr	pc, 1f + 8	@ swi
	ldr	pc, 1f + 12	@ prefetch abort
	ldr	pc, 1f + 16	@ data abort
	nop			@ reserved
	ldr	pc, 1f + 20	@ irq
	b	.		@ fiq
1:
	.long	pios_hang
	.long	trap_und_entry
	.long	trap_swi_entry
	.long	trap_pabt_entry
	.long	trap_dabt_entry
	.long	trap_irq_entry
pios_vectors_end:

CODE32_FN pios_hang
	b	pios_hang

CODE32_FN arch_enter_svc_mode
	mov	r0, sp
	mov	r1, lr
	msr	CPSR_c, #0xd3	@ SVC mode, IRQ+FIQ masked
	mov	sp, r0
	bx	r1

CODE32_FN arch_read_ttb
	mrc	p15, #0, r0, c2, c0, #0
	bx	lr

CODE32_FN arch_write_ttb
	mcr	p15, #0, r0, c2, c0, #0
	bx	lr

CODE32_FN arch_write_dacr
	mcr	p15, #0, r0, c3, c0, #0
	bx	lr

CODE32_FN arch_read_sctlr
	mrc	p15, #0, r0, c1, c0, #0
	bx	lr

CODE32_FN arch_write_sctlr
	mcr	p15, #0, r0, c1, c0, #0
	bx	lr

CODE32_FN arch_mmu_flush
1:	mrc	p15, #0, apsr_nzcv, c7, c14, #3
	bne	1b
	mov	r0, #0
	mcr	p15, #0, r0, c7, c10, #4	@ drain write buffer
	mcr	p15, #0, r0, c7, c5, #0		@ invalidate icache
	mcr	p15, #0, r0, c8, c7, #0		@ invalidate TLB
	bx	lr

CODE32_FN trap_swi_entry
	sub	sp, sp, #80
	stmia	sp, {r0-r12}
	add	r0, sp, #52
	stmia	r0, {sp, lr}^
	mrs	r1, spsr
	mov	r2, #0		@ TRAP_SWI
	mov	r3, #0
	str	lr, [sp, #60]
	str	r1, [sp, #64]
	str	r2, [sp, #68]
	str	r3, [sp, #72]
	str	r3, [sp, #76]
	mov	r0, sp
	bl	trap_dispatch
	b	trap_return

CODE32_FN trap_irq_entry
	sub	lr, lr, #4
	ldr	sp, =exc_tmp
	stmia	sp, {r0, r1, lr}
	mrs	r0, spsr
	str	r0, [sp, #12]
	mov	r0, #1		@ TRAP_IRQ
	str	r0, [sp, #16]
	mov	r0, #0
	str	r0, [sp, #20]
	str	r0, [sp, #24]
	b	trap_common

CODE32_FN trap_dabt_entry
	sub	lr, lr, #8
	ldr	sp, =exc_tmp
	stmia	sp, {r0, r1, lr}
	mrs	r0, spsr
	str	r0, [sp, #12]
	mov	r0, #2		@ TRAP_DABT
	str	r0, [sp, #16]
	mrc	p15, #0, r0, c5, c0, #0
	str	r0, [sp, #20]
	mrc	p15, #0, r0, c6, c0, #0
	str	r0, [sp, #24]
	b	trap_common

CODE32_FN trap_pabt_entry
	sub	lr, lr, #4
	ldr	sp, =exc_tmp
	stmia	sp, {r0, r1, lr}
	mrs	r0, spsr
	str	r0, [sp, #12]
	mov	r0, #3		@ TRAP_PABT
	str	r0, [sp, #16]
	mrc	p15, #0, r0, c5, c0, #1
	orr	r0, r0, #0x100
	str	r0, [sp, #20]
	mrc	p15, #0, r0, c6, c0, #0
	str	r0, [sp, #24]
	b	trap_common

CODE32_FN trap_und_entry
	sub	lr, lr, #4
	ldr	sp, =exc_tmp
	stmia	sp, {r0, r1, lr}
	mrs	r0, spsr
	str	r0, [sp, #12]
	mov	r0, #4		@ TRAP_UND
	str	r0, [sp, #16]
	mov	r0, #0
	str	r0, [sp, #20]
	str	r0, [sp, #24]
	b	trap_common

CODE32_FN trap_common
	msr	CPSR_c, #0xd3	@ SVC mode, IRQ+FIQ masked
	sub	sp, sp, #80
	stmia	sp, {r0-r12}
	ldr	r2, =exc_tmp
	ldmia	r2, {r0, r1, r3, r4, r5, r6, r7}
	stmia	sp, {r0, r1}
	add	r0, sp, #52
	stmia	r0, {sp, lr}^
	@ For a privileged SVC abort save the interrupted bank, not USR.
	and	r0, r4, #31
	cmp	r0, #0x13
	addeq	r0, sp, #80
	streq	r0, [sp, #52]
	streq	lr, [sp, #56]
	str	r3, [sp, #60]
	str	r4, [sp, #64]
	str	r5, [sp, #68]
	str	r6, [sp, #72]
	str	r7, [sp, #76]
	mov	r0, sp
	bl	trap_dispatch

	.global trap_return, trap_enter_user
trap_enter_user:
trap_return:
	mov	sp, r0
	ldr	r1, [sp, #64]
	msr	spsr_cxsf, r1
	and	r2, r1, #0x1f
	cmp	r2, #0x10
	cmpne	r2, #0x1f		@ SSH continuation uses the user/system bank
	bne	1f
	add	r0, sp, #52
	ldmia	r0, {sp, lr}^
	nop
	ldr	lr, [sp, #60]
	ldmia	sp, {r0-r12}
	add	sp, sp, #80
	movs	pc, lr
1:
	ldr	lr, [sp, #60]
	ldmia	sp, {r0-r12}
	add	sp, sp, #80
	movs	pc, lr

CODE32_FN arch_sched_enter
	ldr	r2, =sched_ctx
	mrs	r3, CPSR
	stmia	r2, {r3-r11, sp, lr}
	b	trap_return

CODE32_FN arch_sched_leave
	msr	CPSR_c, #0xd3
	ldr	r2, =sched_ctx
	ldmia	r2!, {r3}
	msr	CPSR_cxsf, r3
	ldmia	r2, {r4-r11, sp, lr}
	bx	lr
