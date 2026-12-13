@ license:GPL-2.0+
@ copyright-holders:Team Europe
@ ARM7 entry (header ARM7 entry 0x03800000).
@ The ARM7 runs from its own WRAM in every mode (DS, DSi, 3DS), like libnds / BlocksDS programs.
@ The RAM test below is kept from v1.15 so that the start-up on a DS stays exactly as before;
@ both results now continue with the normal start-up (the ARM7i section is loaded but not executed).
	.syntax unified
	.arm
	.section .crt0, "ax"
	.global _start
_start:
	ldr	r0, =0x02300000			@ A
	ldr	r1, =0x02700000			@ B (same RAM as A on a DS)
	ldr	r2, [r0]			@ keep A
	ldr	r3, [r1]			@ keep B
	ldr	r4, =0x5A5A1234
	str	r4, [r0]
	ldr	r5, [r1]			@ read B back
	ldr	r6, =0xA5A5EDCB
	str	r6, [r0]
	ldr	r7, [r1]
	str	r3, [r1]			@ restore B, then A
	str	r2, [r0]
	cmp	r5, r4
	cmpeq	r7, r6
	bne	1f				@ values differ: 16 MB main RAM (TWL)
	b	_start_common			@ DS
1:	b	_start_common			@ TWL: same code, from ARM7 WRAM
	.pool
