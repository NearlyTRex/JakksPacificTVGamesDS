@ license:GPL-2.0+
@ copyright-holders:Ryan Holtz, Jonathan Gevaryahu, Team Europe
@ mixer after MAME's SPG2xx audio (BSD-3-Clause, see LICENSE-MAME-BSD.txt)
@ ARM7 mixer kernel: 8-bit PCM, linear interpolation, stereo accumulate.
@ Bit-exact replacement for run_core(kind = 2, mix = 1, interp = 1) in core/spg_audio.c.
@
@ int mix_pcm8i(adst_t *st, int32_t *a2, int32_t gl, int32_t gr, int len, const uint16_t *(*pp)(uint32_t))
@
@ registers in the loops:
@   r0 a2 (accumulator pair pointer)   r1 end         r2 acc        r3 inc
@   r4 bp (byte pointer into the page) r5 current halfword (one main-RAM read per two samples)
@   r6 pl   r7 pr   r8 dl   r9 dr   (gain-scaled interpolation: v = p + (d * t) >> 8)
@   r10, r11, r12, lr temporaries
	.syntax unified
	.arm
	.text

	.equ ST_ACC, 0
	.equ ST_INC, 4
	.equ ST_ADDR, 8
	.equ ST_SHIFT, 12
	.equ ST_PREV, 24
	.equ ST_CUR, 28
	.equ ST_PG, 32
	.equ ST_RAW, 36
	.equ TH, 0x2000000

	@ stack frame (after push {r4-r11, lr})
	.equ L_ST, 0
	.equ L_GL, 4
	.equ L_GR, 8
	.equ L_PP, 12
	.equ L_A2, 16
	.equ L_PAGE, 20         @ word address of the current page
	.equ L_PREV, 24
	.equ L_CUR, 28
	.equ L_PGREAL, 32       @ real page pointer (0 = missing, silent page in use)
	.equ L_PEND, 36         @ end of the current page (byte pointer)
	.equ L_SIZE, 40

	.global mix_pcm8i
mix_pcm8i:
	push	{r4-r11, lr}
	sub	sp, sp, #L_SIZE
	ldr	r12, [sp, #L_SIZE + 36]          @ len
	ldr	lr, [sp, #L_SIZE + 40]           @ pp
	cmp	r12, #0
	movle	r0, #0
	ble	.Lret
	str	r0, [sp, #L_ST]
	str	r2, [sp, #L_GL]
	str	r3, [sp, #L_GR]
	str	lr, [sp, #L_PP]
	str	r1, [sp, #L_A2]
	mov	r10, r0                          @ st
	add	r1, r1, r12, lsl #3              @ end
	mov	r0, r1
	sub	r0, r0, r12, lsl #3              @ a2
	@ source position
	ldr	r4, [r10, #ST_PG]
	str	r4, [sp, #L_PGREAL]
	cmp	r4, #0
	ldreq	r4, =silent_page
	ldr	r12, [r10, #ST_ADDR]
	ldr	lr, [r10, #ST_SHIFT]
	bic	r11, r12, #0x7f0
	bic	r11, r11, #0x00f
	str	r11, [sp, #L_PAGE]
	mov	r12, r12, lsl #21
	mov	r12, r12, lsr #20                @ (addr & 0x7ff) * 2
	cmp	lr, #0
	addne	r12, r12, #1
	add	r4, r4, r12                      @ bp
	sub	r11, r4, r12
	add	r11, r11, #4096
	str	r11, [sp, #L_PEND]
	bic	r5, r4, #1
	ldrh	r5, [r5]                         @ halfword holding the next byte
	@ interpolation state
	ldr	r12, [r10, #ST_PREV]
	ldr	lr, [r10, #ST_CUR]
	str	r12, [sp, #L_PREV]
	str	lr, [sp, #L_CUR]
	ldr	r2, [sp, #L_GL]
	ldr	r3, [sp, #L_GR]
	mul	r6, r12, r2
	mov	r6, r6, asr #14                  @ pl
	mul	r8, lr, r2
	rsb	r8, r6, r8, asr #14              @ dl = cl - pl
	mul	r7, r12, r3
	mov	r7, r7, asr #14                  @ pr
	mul	r9, lr, r3
	rsb	r9, r7, r9, asr #14              @ dr
	ldr	r2, [r10, #ST_ACC]
	ldr	r3, [r10, #ST_INC]
	add	r2, r2, r3                       @ acc += inc (first output sample)
	cmp	r2, #TH
	bhs	.Lfetch

.Lout:
	mov	r12, r2, lsr #17
	and	r12, r12, #255
	ldmia	r0, {r10, r11}
	mul	lr, r8, r12
	add	r10, r10, r6
	add	r10, r10, lr, asr #8
	mul	lr, r9, r12
	add	r11, r11, r7
	add	r11, r11, lr, asr #8
	stmia	r0!, {r10, r11}
	cmp	r0, r1
	beq	.Ldone
	add	r2, r2, r3
	cmp	r2, #TH
	blo	.Lout

.Lfetch:
	tst	r4, #1
	ldrheq	r5, [r4]
	andeq	r12, r5, #255
	movne	r12, r5, lsr #8
	cmp	r12, #255
	beq	.Lstop
	eor	r10, r12, #0x80
	mov	r10, r10, lsl #24
	add	r10, r12, r10, asr #16           @ ns = (int8)(b ^ 0x80) * 256 + b
	add	r4, r4, #1
	ldr	r11, [sp, #L_PEND]
	cmp	r4, r11
	bleq	.Lcross
	ldr	r12, [sp, #L_CUR]
	str	r10, [sp, #L_CUR]
	str	r12, [sp, #L_PREV]
	add	r6, r6, r8                       @ pl = previous cl
	add	r7, r7, r9
	ldr	r11, [sp, #L_GL]
	mul	r12, r10, r11
	rsb	r8, r6, r12, asr #14             @ dl = cl - pl
	ldr	r11, [sp, #L_GR]
	mul	r12, r10, r11
	rsb	r9, r7, r12, asr #14
	sub	r2, r2, #TH
	cmp	r2, #TH
	bhs	.Lfetch
	b	.Lout

	@ next page: bp/r5 for the page that follows (lr = ns must survive)
.Lcross:
	push	{r0-r3, r10, lr}
	ldr	r0, [sp, #24 + L_PAGE]
	add	r0, r0, #0x800
	bic	r0, r0, #0xFC000000
	bic	r0, r0, #0x03C00000              @ & 0x3fffff
	str	r0, [sp, #24 + L_PAGE]
	ldr	r12, [sp, #24 + L_PP]
	mov	lr, pc
	bx	r12
	str	r0, [sp, #24 + L_PGREAL]
	cmp	r0, #0
	ldreq	r0, =silent_page
	mov	r4, r0
	add	r0, r0, #4096
	str	r0, [sp, #24 + L_PEND]
	pop	{r0-r3, r10, lr}
	bx	lr

.Lstop:
	sub	r2, r2, r3                       @ this output sample was not produced
.Ldone:
	ldr	r10, [sp, #L_ST]
	str	r2, [r10, #ST_ACC]
	ldr	r12, [sp, #L_PEND]
	sub	r12, r4, r12
	add	r12, r12, #4096                  @ byte offset in the page
	ldr	r11, [sp, #L_PAGE]
	add	r11, r11, r12, lsr #1
	bic	r11, r11, #0xFC000000
	bic	r11, r11, #0x03C00000
	str	r11, [r10, #ST_ADDR]
	ands	r12, r12, #1
	movne	r12, #8
	str	r12, [r10, #ST_SHIFT]
	ldr	r12, [sp, #L_PREV]
	str	r12, [r10, #ST_PREV]
	ldr	r12, [sp, #L_CUR]
	str	r12, [r10, #ST_CUR]
	ldr	r12, [sp, #L_PGREAL]
	str	r12, [r10, #ST_PG]
	bic	lr, r4, #1
	ldrh	lr, [lr]                         @ raw = current word
	strh	lr, [r10, #ST_RAW]
	ldr	r12, [sp, #L_A2]
	sub	r0, r0, r12
	mov	r0, r0, lsr #3                   @ samples produced
.Lret:
	add	sp, sp, #L_SIZE
	pop	{r4-r11, lr}
	bx	lr
	.pool

	.bss
	.align 2
	.global silent_page
silent_page:
	.space 4096

@ void mix_finish(int32_t *acc, int16_t *l, int16_t *r, int n, int32_t win_l, int32_t win_r, int sh, int32_t mv)
@ out = clamp16((((acc + win) >> sh) * mv) >> 7); acc is cleared
	.text
	.global mix_finish
mix_finish:
	push	{r4-r11, lr}
	add	r12, sp, #36
	ldmia	r12, {r4, r5, r6, r7}            @ win_l, win_r, sh, mv
	mov	r8, #0
	mov	r9, #0
1:	ldmia	r0, {r10, r11}
	stmia	r0!, {r8, r9}
	add	r10, r10, r4
	mov	r10, r10, asr r6
	mul	r12, r10, r7
	mov	r10, r12, asr #7
	add	r12, r10, #0x8000
	movs	r12, r12, lsr #16
	movne	r10, r10, asr #31
	eorne	r10, r10, #0x7f00
	eorne	r10, r10, #0x00ff
	strh	r10, [r1], #2
	add	r11, r11, r5
	mov	r11, r11, asr r6
	mul	r12, r11, r7
	mov	r11, r12, asr #7
	add	r12, r11, #0x8000
	movs	r12, r12, lsr #16
	movne	r11, r11, asr #31
	eorne	r11, r11, #0x7f00
	eorne	r11, r11, #0x00ff
	strh	r11, [r2], #2
	subs	r3, r3, #1
	bne	1b
	pop	{r4-r11, lr}
	bx	lr

@ ---------------------------------------------------------------------------
@ IMA ADPCM, linear interpolation, stereo accumulate.
@ Bit-exact replacement for run_core(kind = 0, mix = 1, interp = 1).
@ int mix_adpcmi(adst_t *st, int32_t *a2, int32_t gl, int32_t gr, int len, const uint16_t *(*pp)(uint32_t))
@   r0 a2   r1 end   r2 acc   r3 inc   r4 wp (halfword pointer)   r5 raw (current word)
@   r6 pl   r7 pr    r8 dl    r9 dr    r10, r11, r12, lr temporaries
	.equ ST_SIG, 16
	.equ ST_STP, 20
	.equ A_ST, 0
	.equ A_GL, 4
	.equ A_GR, 8
	.equ A_PP, 12
	.equ A_A2, 16
	.equ A_PAGE, 20
	.equ A_PREV, 24
	.equ A_CUR, 28
	.equ A_PGREAL, 32
	.equ A_PEND, 36
	.equ A_SHIFT, 40
	.equ A_SIG, 44
	.equ A_STP, 48
	.equ A_SIZE, 56

	.text
	.global mix_adpcmi
mix_adpcmi:
	push	{r4-r11, lr}
	sub	sp, sp, #A_SIZE
	ldr	r12, [sp, #A_SIZE + 36]          @ len
	ldr	lr, [sp, #A_SIZE + 40]           @ pp
	cmp	r12, #0
	movle	r0, #0
	ble	.Laret
	str	r0, [sp, #A_ST]
	str	r2, [sp, #A_GL]
	str	r3, [sp, #A_GR]
	str	lr, [sp, #A_PP]
	str	r1, [sp, #A_A2]
	mov	r10, r0
	mov	r0, r1                           @ a2
	add	r1, r1, r12, lsl #3              @ end
	ldr	r4, [r10, #ST_PG]
	str	r4, [sp, #A_PGREAL]
	cmp	r4, #0
	ldreq	r4, =silent_page
	ldr	r12, [r10, #ST_ADDR]
	bic	r11, r12, #0x7f0
	bic	r11, r11, #0x00f
	str	r11, [sp, #A_PAGE]
	add	r11, r4, #4096
	str	r11, [sp, #A_PEND]
	mov	r12, r12, lsl #21
	add	r4, r4, r12, lsr #20             @ wp = page + (addr & 0x7ff) * 2
	ldrh	r5, [r4]
	ldr	r12, [r10, #ST_SHIFT]
	str	r12, [sp, #A_SHIFT]
	ldr	r12, [r10, #ST_SIG]
	str	r12, [sp, #A_SIG]
	ldr	r12, [r10, #ST_STP]
	str	r12, [sp, #A_STP]
	ldr	r12, [r10, #ST_PREV]
	ldr	lr, [r10, #ST_CUR]
	str	r12, [sp, #A_PREV]
	str	lr, [sp, #A_CUR]
	ldr	r2, [sp, #A_GL]
	ldr	r3, [sp, #A_GR]
	mul	r6, r12, r2
	mov	r6, r6, asr #14
	mul	r8, lr, r2
	rsb	r8, r6, r8, asr #14
	mul	r7, r12, r3
	mov	r7, r7, asr #14
	mul	r9, lr, r3
	rsb	r9, r7, r9, asr #14
	ldr	r2, [r10, #ST_ACC]
	ldr	r3, [r10, #ST_INC]
	add	r2, r2, r3
	cmp	r2, #TH
	bhs	.Lafetch

.Laout:
	mov	r12, r2, lsr #17
	and	r12, r12, #255
	ldmia	r0, {r10, r11}
	mul	lr, r8, r12
	add	r10, r10, r6
	add	r10, r10, lr, asr #8
	mul	lr, r9, r12
	add	r11, r11, r7
	add	r11, r11, lr, asr #8
	stmia	r0!, {r10, r11}
	cmp	r0, r1
	beq	.Ladone
	add	r2, r2, r3
	cmp	r2, #TH
	blo	.Laout

.Lafetch:
	add	r12, r5, #1
	cmp	r12, #0x10000
	beq	.Lastop                          @ end marker word
	ldr	r10, [sp, #A_SHIFT]
	mov	r12, r5, lsr r10
	and	r12, r12, #15                    @ nibble
	ldr	r11, [sp, #A_STP]
	and	lr, r12, #7
	add	lr, lr, r11, lsl #3              @ stp * 8 + (nib & 7)
	ldr	r11, =ima_next
	ldrb	r11, [r11, lr]
	str	r11, [sp, #A_STP]
	ldr	r11, =ima_diff
	add	lr, r11, lr, lsl #1
	ldrh	r11, [lr]                        @ diff
	tst	r12, #8
	rsbne	r11, r11, #0
	ldr	r12, [sp, #A_SIG]
	add	r12, r12, r11
	mov	lr, #0x8000
	cmp	r12, lr
	subge	r12, lr, #1                      @ 32767
	cmn	r12, lr
	rsblt	r12, lr, #0                      @ -32768
	str	r12, [sp, #A_SIG]
	add	r10, r10, #4
	cmp	r10, #16
	moveq	r10, #0
	str	r10, [sp, #A_SHIFT]
	mov	r10, r12                         @ ns
	bne	1f
	add	r4, r4, #2                       @ next word
	ldr	r11, [sp, #A_PEND]
	cmp	r4, r11
	bleq	.Lacross
	ldrh	r5, [r4]
1:	ldr	r12, [sp, #A_CUR]
	str	r10, [sp, #A_CUR]
	str	r12, [sp, #A_PREV]
	add	r6, r6, r8
	add	r7, r7, r9
	ldr	r11, [sp, #A_GL]
	mul	r12, r10, r11
	rsb	r8, r6, r12, asr #14
	ldr	r11, [sp, #A_GR]
	mul	r12, r10, r11
	rsb	r9, r7, r12, asr #14
	sub	r2, r2, #TH
	cmp	r2, #TH
	bhs	.Lafetch
	b	.Laout

.Lacross:
	push	{r0-r3, r10, lr}
	ldr	r0, [sp, #24 + A_PAGE]
	add	r0, r0, #0x800
	bic	r0, r0, #0xFC000000
	bic	r0, r0, #0x03C00000
	str	r0, [sp, #24 + A_PAGE]
	ldr	r12, [sp, #24 + A_PP]
	mov	lr, pc
	bx	r12
	str	r0, [sp, #24 + A_PGREAL]
	cmp	r0, #0
	ldreq	r0, =silent_page
	mov	r4, r0
	add	r0, r0, #4096
	str	r0, [sp, #24 + A_PEND]
	pop	{r0-r3, r10, lr}
	bx	lr

.Lastop:
	sub	r2, r2, r3
.Ladone:
	ldr	r10, [sp, #A_ST]
	str	r2, [r10, #ST_ACC]
	ldr	r12, [sp, #A_PEND]
	sub	r12, r4, r12
	add	r12, r12, #4096                  @ byte offset in the page
	ldr	r11, [sp, #A_PAGE]
	add	r11, r11, r12, lsr #1
	bic	r11, r11, #0xFC000000
	bic	r11, r11, #0x03C00000
	str	r11, [r10, #ST_ADDR]
	ldr	r12, [sp, #A_SHIFT]
	str	r12, [r10, #ST_SHIFT]
	ldr	r12, [sp, #A_SIG]
	str	r12, [r10, #ST_SIG]
	ldr	r12, [sp, #A_STP]
	str	r12, [r10, #ST_STP]
	ldr	r12, [sp, #A_PREV]
	str	r12, [r10, #ST_PREV]
	ldr	r12, [sp, #A_CUR]
	str	r12, [r10, #ST_CUR]
	ldr	r12, [sp, #A_PGREAL]
	str	r12, [r10, #ST_PG]
	strh	r5, [r10, #ST_RAW]
	ldr	r12, [sp, #A_A2]
	sub	r0, r0, r12
	mov	r0, r0, lsr #3
.Laret:
	add	sp, sp, #A_SIZE
	pop	{r4-r11, lr}
	bx	lr
	.pool
