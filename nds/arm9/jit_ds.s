@ license:GPL-2.0+
@ copyright-holders:Team Europe
@ JIT memory helpers (called from generated code). r10 = guest SR, r11 = cpu.icount (live copy).
@ Guest RAM sits at ITCM offset 0, i.e. guest word a is at address 2*a.
	.syntax unified
	.arm
	.section .itcm, "ax"

	.equ OFF_SR, 40
	.equ OFF_ICOUNT, 112
	.equ CPU_BASE, 0x0B000000

	.global jit_rd
jit_rd:
	mov	r0, r0, lsl #10
	mov	r0, r0, lsr #10
	cmp	r0, #0x4000
	bhs	1f
	cmp	r0, #0x2800
	bhs	2f
	mov	r0, r0, lsl #1
	ldrh	r0, [r0]
	bx	lr
1:	ldr	r1, =rom_pages
	mov	r2, r0, lsr #11		@ page (r0 is 22 bit)
	ldr	r1, [r1, r2, lsl #2]
	cmp	r1, #0
	beq	3f
	mov	r2, r0, lsl #21
	mov	r2, r2, lsr #20
	ldrh	r0, [r1, r2]
	bx	lr
3:	push	{r12, lr}
	ldr	r12, =rom_miss
	blx	r12
	pop	{r12, lr}
	bx	lr
2:	cmp	r0, #0x2900		@ 0x2900-0x2fff: plain video memory
	blo	4f
	cmp	r0, #0x3000
	bhs	4f
	ldr	r1, =spgv - 0x5000
	add	r1, r1, r0, lsl #1
	ldrh	r0, [r1]
	bx	lr
4:	push	{r12, lr}
	mov	r12, #CPU_BASE
	str	r10, [r12, #OFF_SR]
	str	r11, [r12, #OFF_ICOUNT]
	ldr	r12, =spg_read
	blx	r12
	mov	r12, #CPU_BASE
	ldr	r10, [r12, #OFF_SR]
	ldr	r11, [r12, #OFF_ICOUNT]
	pop	{r12, lr}
	bx	lr

@ jit_rdN: dynamic read of a non-RAM address (r0) straight into host register rN.
@ ROM fast path inline; MMIO / unmapped pages go through jit_rd. Keeps r2, r4-r12.
	.macro RDN n
	.global jit_rd\n
jit_rd\n:
	mov	r0, r0, lsl #10
	mov	r0, r0, lsr #10
	cmp	r0, #0x4000
	blo	2f
	ldr	r1, =rom_pages
	mov	r3, r0, lsr #11
	ldr	r1, [r1, r3, lsl #2]
	cmp	r1, #0
	beq	2f
	mov	r3, r0, lsl #21
	mov	r3, r3, lsr #20
	ldrh	r\n, [r1, r3]
	bx	lr
2:	push	{r1, r2, r12, lr}
	bl	jit_rd
	pop	{r1, r2, r12, lr}
	mov	r\n, r0
	bx	lr
	.endm
	RDN 3
	RDN 4
	RDN 5
	RDN 6
	RDN 7
	RDN 8
	RDN 9

	.global jit_wr
jit_wr:
	mov	r0, r0, lsl #10
	mov	r0, r0, lsr #10
	cmp	r0, #0x2800
	bhs	1f
	mov	r2, r0, lsl #1
	strh	r1, [r2]
	bx	lr
1:	cmp	r0, #0x4000
	bhs	3f
	cmp	r0, #0x2900		@ 0x2900-0x2fff: plain video memory (palette, sprites, ...)
	blo	2f
	cmp	r0, #0x3000
	bhs	2f
	ldr	r2, =spgv - 0x5000
	add	r2, r2, r0, lsl #1
	strh	r1, [r2]
	bx	lr
2:	push	{r12, lr}
	mov	r12, #CPU_BASE
	str	r10, [r12, #OFF_SR]
	str	r11, [r12, #OFF_ICOUNT]
	ldr	r12, =spg_write
	blx	r12
	mov	r12, #CPU_BASE
	ldr	r10, [r12, #OFF_SR]
	ldr	r11, [r12, #OFF_ICOUNT]
	pop	{r12, lr}
	bx	lr
3:	cmp	r0, #0x3e0000		@ external RAM (some games): page pointer is permanent
	bxlo	lr
	ldr	r2, =rom_pages
	mov	r3, r0, lsr #11
	ldr	r2, [r2, r3, lsl #2]
	cmp	r2, #0
	beq	2b
	mov	r3, r0, lsl #21
	mov	r3, r3, lsr #20
	strh	r1, [r2, r3]
	bx	lr

	.global jit_call_block
jit_call_block:		@ r0 = code, calls code(&cpu)
	mov	r12, r0
	ldr	r0, =cpu
	bx	r12

	.global ic_invalidate_all
ic_invalidate_all:
	mov	r0, #0
	mcr	p15, 0, r0, c7, c5, 0
	bx	lr
	.pool
