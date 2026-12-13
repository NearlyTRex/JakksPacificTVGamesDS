@ license:GPL-2.0+
@ copyright-holders:Team Europe
	.syntax unified
	.arm
	.text
	.global dc_clean_range
dc_clean_range:		@ r0 = addr, r1 = len
	add	r1, r1, r0
	bic	r0, r0, #31
1:	mcr	p15, 0, r0, c7, c10, 1		@ clean dcache line by MVA
	add	r0, r0, #32
	cmp	r0, r1
	blo	1b
	mov	r0, #0
	mcr	p15, 0, r0, c7, c10, 4		@ drain write buffer
	bx	lr

	.global dc_flush_range
dc_flush_range:		@ clean + invalidate
	add	r1, r1, r0
	bic	r0, r0, #31
1:	mcr	p15, 0, r0, c7, c14, 1
	add	r0, r0, #32
	cmp	r0, r1
	blo	1b
	mov	r0, #0
	mcr	p15, 0, r0, c7, c10, 4
	bx	lr

	.global dc_invalidate_range
dc_invalidate_range:
	add	r1, r1, r0
	bic	r0, r0, #31
1:	mcr	p15, 0, r0, c7, c6, 1
	add	r0, r0, #32
	cmp	r0, r1
	blo	1b
	bx	lr

	.global dc_flush_all
dc_flush_all:		@ clean+invalidate whole dcache (4KB, 4 ways x 32 sets)
	mov	r1, #0
1:	mov	r0, #0
2:	orr	r2, r1, r0
	mcr	p15, 0, r2, c7, c14, 2		@ clean+invalidate by set/way
	add	r0, r0, #0x20
	cmp	r0, #0x400
	bne	2b
	add	r1, r1, #0x40000000
	cmp	r1, #0
	bne	1b
	mov	r0, #0
	mcr	p15, 0, r0, c7, c10, 4
	bx	lr

@ ---------------------------------------------------------------- interrupts
@ BIOS IRQ vector -> [DTCM + 0x3FFC]. Runs in IRQ mode with r0-r3, r12, lr saved.
@ The (tiny) IRQ stack is left alone: the C hook runs in SYS mode on the
@ interrupted program's stack.
	.global irq_entry
irq_entry:
	mov	r0, #0x04000000
	ldr	r1, [r0, #0x214]		@ IF
	ldr	r2, [r0, #0x210]		@ IE
	and	r1, r1, r2
	str	r1, [r0, #0x214]		@ acknowledge
	ldr	r3, =0x0B003FF8			@ BIOS IntrWait flags
	ldr	r2, [r3]
	orr	r2, r2, r1
	str	r2, [r3]
	tst	r1, #0x20			@ timer 2: profiler sample of the interrupted pc
	beq	1f
	push	{r1, lr}
	ldr	r0, [sp, #28]			@ BIOS frame {r0-r3, r12, lr} is above our two words
	sub	r0, r0, #4
	ldr	r3, =prof_sample
	blx	r3
	pop	{r1, lr}
1:	tst	r1, #1
	bxeq	lr
	mrs	r2, spsr
	stmfd	sp!, {r2, lr}
	msr	cpsr_c, #0xDF			@ SYS mode, IRQs still masked
	stmfd	sp!, {r3, lr}
	ldr	r3, =vblank_irq
	blx	r3
	ldmfd	sp!, {r3, lr}
	msr	cpsr_c, #0xD2			@ back to IRQ mode
	ldmfd	sp!, {r2, lr}
	msr	spsr_cxsf, r2
	bx	lr

	.global irq_enable_cpu
irq_enable_cpu:
	mrs	r0, cpsr
	bic	r0, r0, #0x80
	msr	cpsr_c, r0
	bx	lr

	.section .itcm, "ax"
	.global cpu_halt
cpu_halt:				@ wait for interrupt (low power); in ITCM so the profiler sees idle time separately
	mov	r0, #0
	mcr	p15, 0, r0, c7, c0, 4
	bx	lr
	.text
	.pool
