@ license:GPL-2.0+
@ copyright-holders:Team Europe
@ ARM9 startup for spgds (bare metal)
	.syntax unified
	.arm
	.section .crt0, "ax"
	.global _start
_start:
	@ the first four instructions match the libnds/BlocksDS startup: loaders such as nds-bootstrap
	@ then treat the program as a modern homebrew that uses the DSi SD slot itself in DSi mode
	@ (no DLDI / ARM7 hooks), and leave the SD controller enabled
	mov	r0, #0x04000000
	str	r0, [r0, #0x208]		@ IME = 0
	mov	r0, #0x13
	msr	cpsr_fc, r0			@ SVC mode (IRQs stay off: IME = 0)

	@ --- CP15: disable MPU, caches, TCMs
	mrc	p15, 0, r0, c1, c0, 0
	ldr	r1, =0x000FF085
	bic	r0, r0, r1
	ldr	r1, =0x00002078			@ keep SBO bits + high vectors
	orr	r0, r0, r1
	mcr	p15, 0, r0, c1, c0, 0

	mov	r0, #0
	mcr	p15, 0, r0, c7, c5, 0		@ invalidate icache
	mcr	p15, 0, r0, c7, c6, 0		@ invalidate dcache
	mcr	p15, 0, r0, c7, c10, 4		@ drain write buffer

	@ --- TCM setup: DTCM at 0x0B000000 (16KB), ITCM at 0 (32MB virtual)
	ldr	r0, =0x0B00000A
	mcr	p15, 0, r0, c9, c1, 0
	mov	r0, #0x20
	mcr	p15, 0, r0, c9, c1, 1

	@ --- MPU regions
	ldr	r0, =0x04000033			@ r0: IO/VRAM 64MB
	mcr	p15, 0, r0, c6, c0, 0
	ldr	r0, =0x0200002F			@ r1: main RAM 16MB (cached; 4MB mirrored on a DS, all real on DSi/3DS in DSi mode)
	mcr	p15, 0, r0, c6, c1, 0
	mov	r0, #0				@ r2: off
	mcr	p15, 0, r0, c6, c2, 0
	ldr	r0, =0x08000035			@ r3: GBA slot 128MB
	mcr	p15, 0, r0, c6, c3, 0
	ldr	r0, =0x0B00001B			@ r4: DTCM 16KB
	mcr	p15, 0, r0, c6, c4, 0
	ldr	r0, =0x00000031			@ r5: ITCM 32MB
	mcr	p15, 0, r0, c6, c5, 0
	ldr	r0, =0xFFFF001F			@ r6: BIOS 64KB
	mcr	p15, 0, r0, c6, c6, 0
	ldr	r0, =0x023E001F			@ r7: ARM9<->ARM7 shared block 64KB (uncached, highest priority)
	mcr	p15, 0, r0, c6, c7, 0

	ldr	r0, =0x33333333			@ full access everywhere
	mcr	p15, 0, r0, c5, c0, 2
	mcr	p15, 0, r0, c5, c0, 3
	mov	r0, #0x42			@ dcache: main RAM + BIOS
	mcr	p15, 0, r0, c2, c0, 0
	mov	r0, #0x42			@ icache: main RAM + BIOS
	mcr	p15, 0, r0, c2, c0, 1
	mov	r0, #0x02			@ write buffer: main RAM
	mcr	p15, 0, r0, c3, c0, 0

	@ --- enable MPU, caches, TCMs
	mrc	p15, 0, r0, c1, c0, 0
	ldr	r1, =0x00055005			@ MPU | dcache | icache | DTCM | ITCM
	orr	r0, r0, r1
	mcr	p15, 0, r0, c1, c0, 0

	@ --- stacks (in DTCM)
	msr	cpsr_c, #0xD2			@ IRQ mode
	ldr	sp, =__sp_irq
	msr	cpsr_c, #0xD3			@ SVC mode
	ldr	sp, =__sp_svc
	msr	cpsr_c, #0xDF			@ SYS mode
	ldr	sp, =__sp_usr

	@ --- copy ITCM code
	ldr	r0, =__itcm_lma
	ldr	r1, =__itcm_start
	ldr	r2, =__itcm_end
	bl	copy_words
	@ --- copy DTCM data
	ldr	r0, =__dtcm_lma
	ldr	r1, =__dtcm_start
	ldr	r2, =__dtcm_end
	bl	copy_words
	@ --- clear sbss (DTCM) and bss
	ldr	r0, =__sbss_start
	ldr	r1, =__sbss_end
	bl	clear_words
	ldr	r0, =__bss_start
	ldr	r1, =__bss_end
	bl	clear_words

	@ make sure the copied code is visible to the instruction side
	mov	r0, #0
	mcr	p15, 0, r0, c7, c10, 4
	mcr	p15, 0, r0, c7, c5, 0

	ldr	r3, =main
	blx	r3
1:	b	1b

copy_words:	@ r0 src, r1 dst, r2 dst_end
	cmp	r1, r2
	bxhs	lr
	ldr	r3, [r0], #4
	str	r3, [r1], #4
	b	copy_words

clear_words:	@ r0 start, r1 end
	mov	r2, #0
1:	cmp	r0, r1
	bxhs	lr
	str	r2, [r0], #4
	b	1b

	.pool
