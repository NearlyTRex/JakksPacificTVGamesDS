@ license:GPL-2.0+
@ copyright-holders:Team Europe
@ ARM7 startup for spgds (bare metal)
	.syntax unified
	.arm
	.section .crt0, "ax"
	.global _start_common
_start_common:
	mov	r0, #0x04000000
	str	r0, [r0, #0x208]		@ IME = 0
	msr	cpsr_c, #0xD2			@ IRQ mode
	ldr	sp, =0x0380FF80
	msr	cpsr_c, #0xD3			@ SVC mode
	ldr	sp, =0x0380FFC0
	msr	cpsr_c, #0xDF			@ SYS mode
	ldr	sp, =0x0380FF00
	ldr	r0, =__bss_start
	ldr	r1, =__bss_end
	mov	r2, #0
1:	cmp	r0, r1
	strlo	r2, [r0], #4
	blo	1b
	ldr	r3, =main
	mov	lr, pc
	bx	r3
2:	b	2b
	.pool
