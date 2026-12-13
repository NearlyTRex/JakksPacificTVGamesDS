@ license:GPL-2.0+
@ copyright-holders:Team Europe
@ video helpers in ARM asm
	.syntax unified
	.arm
	.text

@ void ram_eval_asm(uint32_t c0, uint32_t c1, uint16_t fr, const ram_eval_ctx_t *ctx)
@ ctx: { const uint32_t *ram; uint16_t *stamp; uint32_t (*sig)[2]; uint32_t *chg }
@ For every 16-word chunk c in [c0, c1] not yet stamped with fr: stamp it, compute two
@ signatures (rotated sum, rotated xor), compare with sig[c] and set/clear bit c in chg.
	.global ram_eval_asm
	.type ram_eval_asm, %function
@ signatures: s = Horner(a0..a7) with K = 0x9E3779B1, x = xor of a_k ror (5k mod 32)
ram_eval_asm:
	push	{r4-r11, lr}
	sub	sp, sp, #16
	str	r2, [sp]			@ fr
	ldr	r12, [r3, #12]
	str	r12, [sp, #4]			@ chg
	ldr	r12, [r3, #8]
	str	r12, [sp, #8]			@ sig
	ldr	lr, [r3, #0]			@ ram
	add	lr, lr, r0, lsl #5
	ldr	r4, [r3, #4]			@ stamp
	add	r2, r4, r0, lsl #1
	add	r1, r1, #1			@ end (exclusive)
	ldr	r12, =0x9E3779B1
1:
	ldrh	r4, [r2], #2
	ldr	r3, [sp]
	cmp	r4, r3
	beq	2f
	strh	r3, [r2, #-2]
	ldmia	lr, {r4-r11}
	mla	r3, r4, r12, r5
	mla	r3, r12, r3, r6
	mla	r3, r12, r3, r7
	mla	r3, r12, r3, r8
	mla	r3, r12, r3, r9
	mla	r3, r12, r3, r10
	mla	r3, r12, r3, r11
	eor	r4, r4, r5, ror #5
	eor	r4, r4, r6, ror #10
	eor	r4, r4, r7, ror #15
	eor	r4, r4, r8, ror #20
	eor	r4, r4, r9, ror #25
	eor	r4, r4, r10, ror #30
	eor	r4, r4, r11, ror #3
	ldr	r5, [sp, #8]
	add	r5, r5, r0, lsl #3
	ldmia	r5, {r6, r7}
	and	r8, r0, #31
	mov	r9, #1
	lsl	r8, r9, r8
	ldr	r9, [sp, #4]
	lsr	r10, r0, #5
	add	r9, r9, r10, lsl #2
	ldr	r10, [r9]
	cmp	r6, r3
	cmpeq	r7, r4
	biceq	r10, r10, r8
	orrne	r10, r10, r8
	stmiane	r5, {r3, r4}
	str	r10, [r9]
2:
	add	lr, lr, #32
	add	r0, r0, #1
	cmp	r0, r1
	blo	1b
	add	sp, sp, #16
	pop	{r4-r11, lr}
	bx	lr
	.pool
	.size ram_eval_asm, . - ram_eval_asm
