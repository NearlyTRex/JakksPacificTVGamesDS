// license:GPL-2.0+
// copyright-holders:Segher Boessenkool, Ryan Holtz, David Haywood, Team Europe
// u'nSP semantics follow MAME's u'nSP core (GPL-2.0+)
/*
 * u'nSP -> ARMv5 dynamic recompiler (for the Nintendo DS ARM9).
 *
 * Guest registers live in host registers while a block runs:
 *   r4=SP r5=R1 r6=R2 r7=R3 r8=R4 r9=BP r10=SR r11=host address of guest RAM
 * The cpu state struct lives at the fixed address CPU_BASE (DTCM on the DS).
 * Blocks are chained directly when the target is known; dynamic exits do a
 * hash lookup in generated code before falling back to C.
 * Scratch: r0-r3, r12 (lr is clobbered by helper calls).
 * Guest flags live in r10 (guest SR format).  Flags are only computed when a
 * later instruction (or the block exit) may observe them.
 * Unsupported instructions end a block and are run by the interpreter.
 */
#include <string.h>
#ifdef JIT_UC
#include <stdio.h>
#include <stdlib.h>
#endif
#include <stddef.h>
#include "spg.h"
#include "jit.h"

#define G(g)   (4 + (g))
#define RSR    10
#define RIC    11     /* host r11 = cpu.icount while generated code runs (guest RAM needs no base: it is at address 0) */
#define R12    12

#define AL  0xE
#define EQ  0x0
#define NE  0x1
#define CS_ 0x2
#define LS_ 0x9
#define MI  0x4
#define GT  0xC
#define LT  0xB

enum { AND = 0, EOR, SUB, RSB, ADD, ADC, SBC, RSC, TST, TEQ, CMP, CMN, ORR, MOV, BIC, MVN };
enum { LSL = 0, LSR, ASR, ROR };

#ifdef SPG_3DS_FIXED
/* 3DS: cpu state and guest RAM at fixed heap addresses (see spg.h); host address of guest word a = RAMB + 2*a */
#define CPU_BASE   SPG_3DS_CPU_BASE
#define RAMB       SPG_3DS_RAM_BASE
#else
#define CPU_BASE   0x0B000000u
#define RAMB       0u          /* DS: guest RAM at ITCM address 0 */
#endif
#define OFF_R(n)   (offsetof(unsp_t, r) + (n) * 4)
#define OFF_SIRQ   offsetof(unsp_t, sirq)
#define BODY_OFF   20
#define CC_ 0x3
#define LE_ 0xD
#define OFF_ICOUNT offsetof(unsp_t, icount)
#define OFF_RAM    offsetof(unsp_t, ram_base)
#define OFF_FTAB   offsetof(unsp_t, flagtab)
#define OFF_JTMP   offsetof(unsp_t, jtmp)
#define OFF_RASIDX offsetof(unsp_t, ras_idx)
#define OFF_RAS    offsetof(unsp_t, ras)
#define OFF_DC     offsetof(unsp_t, dcache)
#define OFF_SB     offsetof(unsp_t, sb)
#define OFF_IREQ   offsetof(unsp_t, interp_req)

jit_cfg_t jit_cfg;
jit_stats_t jit_stats;

static uint32_t *cp, *cend;
/* cold code (taken-branch exits, guard failures) lives in its own area so the hot paths stay dense in the I-cache */
/* cold code is allocated in 4KB chunks from the end of the buffer downwards; hot code grows upwards */
#define COLD_CHUNK 4096
static uint32_t *cold_cp, *cold_lim, *cold_bottom, *cold_start, *cold_endp, *hot_save, *cold_sync;
static void sync_range(uint32_t *a, uint32_t *b);
static void cold_reserve(void)
{
	if ((uint8_t *)cold_lim - (uint8_t *)cold_cp < 256) {
		sync_range(cold_sync, cold_cp);
		cold_bottom = (uint32_t *)((uint8_t *)cold_bottom - COLD_CHUNK);
		cold_cp = cold_sync = cold_bottom;
		cold_lim = (uint32_t *)((uint8_t *)cold_bottom + COLD_CHUNK);
		cend = cold_bottom;
	}
}
/* address of the next cold code (reserves room first, so it stays valid) */
static uint32_t taddr(const uint32_t *p);
static uint32_t cold_addr(void) { cold_reserve(); return taddr(cold_cp); }
static void cold_begin(void) { cold_reserve(); hot_save = cp; cp = cold_cp; }
static void cold_end(void) { cold_cp = cp; cp = hot_save; }
static uint32_t epi_addr, epi_idle_addr, epi_nocyc_addr, epi_regs_addr, dyn_addr, link_addr;
static uint32_t rd_stub[10];   /* slow-path reads that deliver the value into r4..r9 */
/* shared slow-path thunks: rdt[a][d]: read [ra] into rd; wrt[a][s]: write rs to [ra]; wr_from[s]: write rs to [r0] */
static uint32_t rdt[11][10], wrt[11][11], wr_from[11];
#define THUNK_BYTES (4 * (7 * 2 + 49 * 2 + 49 * 2))

/* block hash */
#define HASH_BITS 11   /* sets */
#define WAYS 4
typedef struct { uint32_t lpc; uint32_t code; } hent_t;
static hent_t htab[(1 << HASH_BITS) * WAYS] __attribute__((aligned(4096)));
static uint8_t hrr[1 << HASH_BITS];
#define JIT_INTERP 1u

static inline uint32_t taddr(const uint32_t *p) { return jit_cfg.code_target + (uint32_t)((uintptr_t)p - (uintptr_t)jit_cfg.code_host); }
static inline void emit(uint32_t w) { *cp++ = w; }

static int enc_imm(uint32_t v, uint32_t *out)
{
	for (int r = 0; r < 16; r++) {
		uint32_t x = (v << (2 * r)) | (r ? (v >> (32 - 2 * r)) : 0);
		if (x < 256) { *out = (r << 8) | x; return 1; }
	}
	return 0;
}

static void dp_r(int cond, int opc, int s, int rd, int rn, int rm, int sht, int sha)
{
	emit((cond << 28) | (opc << 21) | (s << 20) | (rn << 16) | (rd << 12) | ((sha & 31) << 7) | (sht << 5) | rm);
}
static void dp_i(int cond, int opc, int s, int rd, int rn, uint32_t imm)
{
	uint32_t e;
	if (!enc_imm(imm, &e)) { jit_stats.errors++; e = 0; }
	emit((cond << 28) | (1 << 25) | (opc << 21) | (s << 20) | (rn << 16) | (rd << 12) | e);
}
#define MOVR(rd, rm)            do { if ((rd) != (rm)) dp_r(AL, MOV, 0, rd, 0, rm, LSL, 0); } while (0)
#define MOVRS(rd, rm, t, a)     dp_r(AL, MOV, 0, rd, 0, rm, t, a)

static void mov_imm(int rd, uint32_t v)
{
	uint32_t e;
	if (enc_imm(v, &e)) { dp_i(AL, MOV, 0, rd, 0, v); return; }
	if (enc_imm(~v, &e)) { dp_i(AL, MVN, 0, rd, 0, ~v); return; }
	int first = 1;
	while (v) {
		int p = __builtin_ctz(v) & ~1;
		uint32_t chunk = v & (0xffu << p);
		if (first) dp_i(AL, MOV, 0, rd, 0, chunk); else dp_i(AL, ORR, 0, rd, rd, chunk);
		v &= ~chunk; first = 0;
	}
	if (first) dp_i(AL, MOV, 0, rd, 0, 0);
}

static void ldr_imm(int rd, int rn, uint32_t off) { emit(0xE5900000 | (rn << 16) | (rd << 12) | off); }
static void str_imm(int rd, int rn, uint32_t off) { emit(0xE5800000 | (rn << 16) | (rd << 12) | off); }
static void ldrb_imm(int rd, int rn, uint32_t off) { emit(0xE5D00000 | (rn << 16) | (rd << 12) | off); }
static void ldrh_regc(int c, int rd, int rn, int rm) { emit((c << 28) | 0x019000B0 | (rn << 16) | (rd << 12) | rm); }
static void strh_regc(int c, int rd, int rn, int rm) { emit((c << 28) | 0x018000B0 | (rn << 16) | (rd << 12) | rm); }
#define ldrh_reg(rd, rn, rm) ldrh_regc(AL, rd, rn, rm)
static void ldrh0c(int c, int rd, int rn) { emit((c << 28) | 0x01D000B0 | (rn << 16) | (rd << 12)); }   /* ldrh rd, [rn] */
static void strh0c(int c, int rd, int rn) { emit((c << 28) | 0x01C000B0 | (rn << 16) | (rd << 12)); }   /* strh rd, [rn] */
#define strh_reg(rd, rn, rm) strh_regc(AL, rd, rn, rm)
static void cpu_base(int r) { dp_i(AL, MOV, 0, r, 0, CPU_BASE); }
/* host address of guest RAM: rd = 2*ra (+ RAMB); on the DS (RAMB = 0) the memory instruction itself doubles the address */
static void ram_or(int c, int r) { if (RAMB) dp_i(c, ORR, 0, r, r, RAMB); }

static void branch_to(int cond, uint32_t target, int link)
{
	int32_t off = ((int32_t)target - (int32_t)(taddr(cp) + 8)) >> 2;
	emit((cond << 28) | (link ? 0x0B000000 : 0x0A000000) | (off & 0xFFFFFF));
}
static uint32_t *branch_fwd(int cond) { uint32_t *p = cp; emit((cond << 28) | 0x0A000000); return p; }
static void patch_here(uint32_t *p)
{
	int32_t off = ((int32_t)taddr(cp) - (int32_t)(taddr(p) + 8)) >> 2;
	*p = (*p & 0xFF000000) | (off & 0xFFFFFF);
}

/* ------------------------------------------------------------ flag helpers */

static void mat_full(void)
{
	/* host NZCV (from a 16-bit op done in the top halfword) -> guest N Z S C */
	dp_i(AL, BIC, 0, RSR, RSR, 0x3C0);
	dp_i(MI, ORR, 0, RSR, RSR, 0x200);
	dp_i(EQ, ORR, 0, RSR, RSR, 0x100);
	dp_i(LT, ORR, 0, RSR, RSR, 0x80);
	dp_i(CS_, ORR, 0, RSR, RSR, 0x40);
}

static void mat_nz(int r)
{
	/* guest N/Z of the low halfword of r (clobbers r12 and the host flags) */
	dp_r(AL, MOV, 1, R12, 0, r, LSL, 16);
	dp_i(AL, BIC, 0, RSR, RSR, 0x300);
	dp_i(MI, ORR, 0, RSR, RSR, 0x200);
	dp_i(EQ, ORR, 0, RSR, RSR, 0x100);
}

static void mask16(int r) { MOVRS(r, r, LSL, 16); MOVRS(r, r, LSR, 16); }
/* guest N/Z of a value known at compile time */
static void mat_nz_const(uint32_t v)
{
	v &= 0xffff;
	dp_i(AL, BIC, 0, RSR, RSR, 0x300);
	if (v & 0x8000) dp_i(AL, ORR, 0, RSR, RSR, 0x200);
	else if (!v) dp_i(AL, ORR, 0, RSR, RSR, 0x100);
}
/* ldrh/strh rd, [rn, rm]  (rn == rm: guest word address -> RAM byte address) */
static void ldrh_rr(int c, int rd, int rn, int rm) { emit((c << 28) | 0x019000B0 | (rn << 16) | (rd << 12) | rm); }
static void strh_rr(int c, int rd, int rn, int rm) { emit((c << 28) | 0x018000B0 | (rn << 16) | (rd << 12) | rm); }

/* ------------------------------------------------------------ memory access */

static void call(uint32_t fn) { branch_to(AL, fn, 1); }

/* value -> r0 */
static void read_const(uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x2800) {
		mov_imm(3, RAMB + a * 2);
		ldrh0c(AL, 0, 3);
	} else if (a >= 0x4000 && !(spg.extram && a >= 0x3e0000)) {
		mov_imm(0, spg_mem_read(a));
	} else {
		mov_imm(0, a);
		call(jit_cfg.h_read);
	}
}

/* value -> r3 */
static void read_const3(uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x2800) {
		mov_imm(3, RAMB + a * 2);
		ldrh0c(AL, 3, 3);
	} else if (a >= 0x4000 && !(spg.extram && a >= 0x3e0000)) {
		mov_imm(3, spg_mem_read(a));
	} else {
		mov_imm(0, a);
		call(jit_cfg.h_read3);
	}
}

/* data in r1 */
static void write_const(uint32_t a);
static void strh_pos(int rd, int rn, uint32_t off) { emit(0xE1C000B0 | (rn << 16) | (rd << 12) | ((off >> 4) << 8) | (off & 15)); }
static void ldrh_posx(int rd, int rn, uint32_t off) { emit(0xE1D000B0 | (rn << 16) | (rd << 12) | ((off >> 4) << 8) | (off & 15)); }
/* store guest register src to a constant address (RAM: 2 instructions, base + 8-bit offset) */
static void write_const_from(int src, uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x2800) {
		uint32_t h = a * 2;
		mov_imm(3, RAMB + (h & ~0xffu));
		strh_pos(src, 3, h & 0xff);
		return;
	}
	if (src != 1) MOVR(1, src);
	write_const(a);
}
static void write_const(uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x2800) {
		uint32_t h = a * 2;
		mov_imm(3, RAMB + (h & ~0xffu));
		strh_pos(1, 3, h & 0xff);
	} else if (a < 0x4000 || (spg.extram && a >= 0x3e0000)) {
		mov_imm(0, a);
		call(jit_cfg.h_write);
	}
}

/* ------------------------------------------------------------ decoding */

enum { K_ALU = 1, K_BRANCH, K_CALL, K_JMPF, K_PUSH, K_POP, K_MUL };
enum { FW_NONE = 0, FW_NZ, FW_NZSC, FW_SR };

typedef struct {
	uint32_t lpc;
	uint16_t op, imm;
	uint8_t len, kind, fw, fr, mat, ends;
	uint8_t fused, mat_after;   /* branch: test the host flags of the preceding add/sub/cmp */
	uint8_t hostfl;             /* producer: set host NZCV but do not materialize guest flags */
	uint8_t cycles;
	uint8_t shift;
} dins_t;

/* does the instruction modify guest bp (r5)? */
static int writes_bp(const dins_t *d)
{
	uint16_t op = d->op;
	uint32_t op0 = op >> 12, opa = (op >> 9) & 7, op1 = (op >> 6) & 7, opn = (op >> 3) & 7, opb = op & 7;
	switch (d->kind) {
	case K_ALU: {
		int wr = !(op0 == 4 || op0 == 12 || op0 == 13) && !(op1 == 4 && opn == 3 && !d->shift);
		if (wr && opa == 5) return 1;
		if (op1 == 3 && (opn & 3) && opb == 5) return 1;
		return 0;
	}
	case K_POP: { for (uint32_t i = 0, rr = opa + 1; i < opn; i++, rr++) if (rr == 5) return 1; return opb == 5; }
	case K_PUSH: return opb == 5;
	case K_MUL: case K_BRANCH: return 0;
	default: return 1;
	}
}
static int is_bp_access(const dins_t *d)
{
	if (d->kind != K_ALU || d->shift) return 0;
	uint32_t op1 = (d->op >> 6) & 7;
	return op1 == 0 || (op1 == 3 && (d->op & 0x3f) == 5);   /* [bp+imm6] or [bp] */
}
static uint32_t bp_off(const dins_t *d) { return ((d->op >> 6) & 7) ? 0 : d->op & 0x3f; }

static int decode(uint32_t lpc, dins_t *d)
{
	uint16_t op = spg_mem_read(lpc);
	uint32_t op0 = op >> 12, opa = (op >> 9) & 7, op1 = (op >> 6) & 7, opn = (op >> 3) & 7, opb = op & 7;
	memset(d, 0, sizeof(*d));
	d->lpc = lpc; d->op = op; d->len = 1;

	if (op0 == 0xf) {
		if ((op & 0xf3c0) == 0xf040) {          /* call */
			d->kind = K_CALL; d->len = 2; d->imm = spg_mem_read(lpc + 1);
			d->fr = 1; d->cycles = 9; d->ends = 1; return 1;
		}
		if ((op & 0xffc0) == 0xfe80) {          /* jmpf */
			d->kind = K_JMPF; d->len = 2; d->imm = spg_mem_read(lpc + 1);
			d->cycles = 5; d->ends = 1; return 1;
		}
		/* mul.ss (f108) / mul.us (f008): r4:r3 = ra * rb, flags unchanged */
		if (((op & 0xf1f8) == 0xf108 || (op & 0xf1f8) == 0xf008) && opa < 6 && opb < 6) {
			d->kind = K_MUL; d->cycles = 12; return 1;
		}
		return 0;
	}
	if (opa == 7 && op1 < 2) {                  /* conditional branch / jmp */
		d->kind = K_BRANCH; d->fr = (op0 != 14); d->ends = (op0 == 14); return 1;   /* conditional: block continues on the fall-through path */
	}
	if (op0 == 0xe) return 0;
	if (op1 == 2) {
		if (op0 == 0x0d) {
			if (opb == 7 || opn == 0) return 0;
			d->kind = K_PUSH; d->cycles = 4 + 2 * opn;
			for (uint32_t i = 0, rr = opa; i < opn; i++, rr--) if ((rr & 7) == 6) d->fr = 1;
			return 1;
		}
		if (op0 == 0x09 && op != 0x9a98) {
			if (opb == 7 || opn == 0) return 0;
			d->kind = K_POP; d->cycles = 4 + 2 * opn;
			for (uint32_t i = 0, rr = opa + 1; i < opn; i++, rr++) {
				if (rr == 6) { d->fw = FW_SR; d->ends = 1; }
				if (rr == 7) { d->ends = 1; if (i != opn - 1) return 0; }
			}
			return 1;
		}
		return 0;
	}
	/* ALU */
	switch (op0) {
	case 0: case 1: case 2: case 3: case 4: case 6: case 8: case 9: case 10: case 11: case 12: case 13: break;
	default: return 0;
	}
	int store = (op0 == 0x0d);
	switch (op1) {
	case 0: d->cycles = 6; break;
	case 1: if (store) return 0; d->cycles = 2; break;
	case 3: if (opb >= 6) return 0; d->cycles = (opa == 7 ? 7 : 6); break;
	case 5: case 6:
		if (store) return 0;
		d->cycles = (opa == 7 ? 5 : 3);
		d->shift = 1;
		break;
	case 4:
		if (opn > 3) {
			if (store) return 0;
			d->cycles = (opa == 7 ? 5 : 3);
			d->shift = 1;
			break;
		}
		if (store && opn < 2) return 0;
		if (opn == 0) d->cycles = (opa == 7 ? 5 : 3);
		else if (opn == 1) d->cycles = (opa == 7 ? 5 : 4);
		else d->cycles = (opa == 7 ? 8 : 7);
		if (opn) { d->len = 2; d->imm = spg_mem_read(lpc + 1); }
		break;
	case 7: d->cycles = (opa == 7 ? 6 : 5); break;
	default: return 0;
	}
	d->kind = K_ALU;
	int uf = (opa != 7);
	if (uf) {
		if (op0 <= 4) d->fw = FW_NZSC;
		else if (op0 != 0x0d) d->fw = FW_NZ;
	}
	if (op0 == 1 || op0 == 3) d->fr = 1;       /* adc/sbc read carry */
	/* sources reading SR */
	/* (for [bp+imm6], #imm6 and [imm6] the low bits are part of the immediate, not a register) */
	if (opa == 6 || (opb == 6 && op1 != 0 && op1 != 1 && op1 != 7)) d->fr = 1;
	/* destination */
	int writes_reg = !(op0 == 4 || op0 == 12 || op0 == 13) && !(op1 == 4 && opn == 3);
	if (d->shift) writes_reg = !(op0 == 4 || op0 == 12 || op0 == 13);
	if (writes_reg && opa == 6) { d->fw = FW_SR; }   /* block continues if CS is unchanged */
	if (writes_reg && opa == 7) d->ends = 1;
	return 1;
}

/* ------------------------------------------------------------ code generation */

static uint32_t cur_cs;       /* code segment of the block */
static int blk_cycles;        /* cycles consumed so far on the current path */
static int bp_fast;           /* bp+imm6 is known to address RAM (guard passed, bp unchanged) */
static const dins_t *next_ins; /* instruction after the one being generated (or 0) */
/* a 32-bit compare stood in for the 16-bit one: the taken path must redo it before materializing flags */
static int redo_cmp, redo_a, redo_b; static uint32_t redo_imm;

/* emit exit: r0 = pc16 (already set or constant), cycles */
static void exit_static(uint32_t target_lpc, int cycles, int idle)
{
	uint32_t cs = (target_lpc >> 16) & 0x3f;
	if (cs != cur_cs) {
		dp_i(AL, BIC, 0, RSR, RSR, 0x3f);
		if (cs) dp_i(AL, ORR, 0, RSR, RSR, cs);
	}
	if (idle || !jit_cfg.chain) {
		mov_imm(0, target_lpc & 0xffff);
		mov_imm(1, cycles);
		branch_to(AL, idle ? epi_idle_addr : epi_addr, 0);
		return;
	}
	/* hot path: account cycles and continue in the (linked) target block */
	uint32_t e;
	if (enc_imm(cycles, &e)) dp_i(AL, SUB, 1, RIC, RIC, cycles);
	else { mov_imm(1, cycles); dp_r(AL, SUB, 1, RIC, RIC, 1, LSL, 0); }
	if (cp >= cold_bottom) {
		/* already emitting cold code */
		uint32_t *out = branch_fwd(LE_);
		branch_to(AL, link_addr, 1);          /* patched to "b target_body" once linked */
		emit(target_lpc);
		patch_here(out);
		mov_imm(0, target_lpc & 0xffff);
		branch_to(AL, epi_nocyc_addr, 0);
		return;
	}
	branch_to(LE_, cold_addr(), 0);     /* time slice used up: cold */
	branch_to(AL, link_addr, 1);          /* patched to "b target_body" once linked */
	emit(target_lpc);
	cold_begin();
	mov_imm(0, target_lpc & 0xffff);
	branch_to(AL, epi_nocyc_addr, 0);
	cold_end();
}
static void exit_dynamic(int cycles)
{
	/* r0 holds the new pc16 */
	mov_imm(1, cycles);
	branch_to(AL, jit_cfg.chain ? dyn_addr : epi_addr, 0);
}

/* get guest register as host register (PC -> constant in 'scratch') */
static int src_reg(uint32_t g, uint32_t pc16, int scratch)
{
	if (g == 7) { mov_imm(scratch, pc16); return scratch; }
	return G(g);
}

static void set_reg(uint32_t g, int hr)
{
	if (g < 7) { if (G(g) != hr) MOVR(G(g), hr); }
}

/* dynamic read: address in r0 -> value r3 */
static void read_dyn3(void)
{
	dp_i(AL, CMP, 1, 0, 0, 0x2800);
	dp_r(CC_, MOV, 0, 1, 0, 0, LSL, 1);
	ram_or(CC_, 1);
	ldrh0c(CC_, 3, 1);
	branch_to(CS_, jit_cfg.h_read3, 1);
}
/* dynamic read: address in r0 -> value r0 (inline RAM fast path) */
static void read_dyn(void)
{
	dp_i(AL, CMP, 1, 0, 0, 0x2800);
	dp_r(CC_, MOV, 0, 1, 0, 0, LSL, 1);
	ram_or(CC_, 1);
	ldrh0c(CC_, 0, 1);
	branch_to(CS_, jit_cfg.h_read, 1);
}
/* dynamic write: address r0, data r1 */
static void write_dyn(void)
{
	dp_i(AL, CMP, 1, 0, 0, 0x2800);
	dp_r(CC_, MOV, 0, 2, 0, 0, LSL, 1);
	ram_or(CC_, 2);
	strh0c(CC_, 1, 2);
	branch_to(CS_, jit_cfg.h_write, 1);
}

/* dynamic read: address in r0 -> value in host reg rd (r3..r9); 'over': r0 may exceed 0xffff (bp+imm) */
static void read_dyn_rd(int rd, int over)
{
	dp_i(AL, CMP, 1, 0, 0, 0x2800);
	if (RAMB) { dp_r(CC_, ADD, 0, 0, 0, 0, LSL, 0); ram_or(CC_, 0); ldrh0c(CC_, rd, 0); }
	else ldrh_rr(CC_, rd, 0, 0);
	uint32_t stub = rd == 3 ? jit_cfg.h_read3 : rd_stub[rd];
	if (!over) { branch_to(CS_, stub, 1); return; }
	branch_to(CS_, cold_addr(), 1);
	cold_begin();
	dp_i(AL, BIC, 0, 0, 0, 0x10000);
	branch_to(AL, stub, 0);
	cold_end();
}
/* dynamic write: address r0, data in host reg src */
static void write_dyn_from(int src, int over)
{
	dp_i(AL, CMP, 1, 0, 0, 0x2800);
	if (RAMB) { dp_r(CC_, ADD, 0, 0, 0, 0, LSL, 0); ram_or(CC_, 0); strh0c(CC_, src, 0); }
	else strh_rr(CC_, src, 0, 0);
	if (!over && src == 1) { branch_to(CS_, jit_cfg.h_write, 1); return; }
	if (!over && src >= 4 && src <= 10) { branch_to(CS_, wr_from[src], 1); return; }
	branch_to(CS_, cold_addr(), 1);
	cold_begin();
	if (over) dp_i(AL, BIC, 0, 0, 0, 0x10000);
	if (src != 1) MOVR(1, src);
	branch_to(AL, jit_cfg.h_write, 0);
	cold_end();
}
/* constant read -> host reg rd */
static void read_const_rd(int rd, uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x2800) {
		uint32_t h = a * 2;
		int b = rd == 3 ? 3 : 1;
		mov_imm(b, RAMB + (h & ~0xffu));
		ldrh_posx(rd, b, h & 0xff);
	} else if (a >= 0x4000 && !(spg.extram && a >= 0x3e0000)) {
		mov_imm(rd, spg_mem_read(a));
	} else {
		mov_imm(0, a);
		call(jit_cfg.h_read3);
		if (rd != 3) MOVR(rd, 3);
	}
}

static void strh_neg(int rd, int rn, uint32_t off) { emit(0xE14000B0 | (rn << 16) | (rd << 12) | ((off >> 4) << 8) | (off & 15)); }
static void ldrh_pos(int rd, int rn, uint32_t off) { emit(0xE1D000B0 | (rn << 16) | (rd << 12) | ((off >> 4) << 8) | (off & 15)); }

static void gen_indirect_addr(uint32_t opn, uint32_t opb)
{
	/* computes address into r0 and applies inc/dec to guest[opb] */
	int r = G(opb);
	int ds = (opn & 4) != 0;
	int mode = opn & 3;
	if (mode == 3) {            /* pre-increment */
		dp_i(AL, ADD, 0, r, r, 1);
		dp_i(AL, CMP, 1, 0, r, 0x10000);
		dp_i(EQ, MOV, 0, r, 0, 0);
		if (ds) { dp_i(EQ, ADD, 0, RSR, RSR, 0x400); dp_i(EQ, BIC, 0, RSR, RSR, 0x10000); }
	}
	if (ds) {
		MOVRS(0, RSR, LSR, 10);
		dp_r(AL, ORR, 0, 0, r, 0, LSL, 16);
	} else MOVR(0, r);
	if (mode == 1) {            /* post-decrement */
		dp_i(AL, SUB, 1, r, r, 1);
		dp_i(MI, ADD, 0, r, r, 0x10000);
		if (ds) { dp_i(MI, SUB, 0, RSR, RSR, 0x400); MOVRS(RSR, RSR, LSL, 16); MOVRS(RSR, RSR, LSR, 16); }
	} else if (mode == 2) {     /* post-increment */
		dp_i(AL, ADD, 0, r, r, 1);
		dp_i(AL, CMP, 1, 0, r, 0x10000);
		dp_i(EQ, MOV, 0, r, 0, 0);
		if (ds) { dp_i(EQ, ADD, 0, RSR, RSR, 0x400); dp_i(EQ, BIC, 0, RSR, RSR, 0x10000); }
	}
}

/* does the code from t (following jumps / not-taken branches) come back to br
 * without side effects?  Then the jump at br closes an idle (polling) loop. */
static int idle_path(uint32_t t, uint32_t br)
{
	uint32_t a = t;
	for (int n = 0; n < 12; n++) {
		if (a == br) return 1;
		uint16_t op = spg_mem_read(a);
		uint32_t op0 = op >> 12, opa = (op >> 9) & 7, op1 = (op >> 6) & 7, opn = (op >> 3) & 7;
		if (op0 == 9 && opa == 7 && op1 == 4 && opn == 1) { a = (a & 0x3f0000) | spg_mem_read(a + 1); continue; }
		if (opa == 7 && op1 < 2) {
			if (op0 == 14) {           /* jmp */
				uint32_t next = a + 1;
				a = (op1 == 0 ? next + (op & 0x3f) : next - (op & 0x3f)) & 0x3fffff;
			} else if (op0 < 14) a++;  /* conditional: the loop continues on the fall-through path */
			else return 0;
			continue;
		}
		if (op0 != 9 && op0 != 4 && op0 != 0xc) return 0;
		if (opa >= 6) return 0;
		switch (op1) {
		case 0: case 1: case 7: a++; break;
		case 3: if (opn & 3) return 0; a++; break;
		case 4: if (opn == 0) a++; else if (opn == 1 || opn == 2) a += 2; else return 0; break;
		default: return 0;
		}
	}
	return a == br;
}

/* compare whose flags only feed the following fused branch on Z or C: a plain 32-bit compare of the
 * zero-extended operands gives the same Z and C */
static int cmp_zc_only(const dins_t *d)
{
	if (!d->hostfl || d->mat || !next_ins || !next_ins->fused || next_ins->mat_after) return 0;
	uint32_t c = next_ins->op >> 12;
	return c == 0 || c == 1 || c == 4 || c == 5;
}

/* returns 1 if block must end after this instruction (exit emitted) */
static int gen_alu(dins_t *d)
{
	uint16_t op = d->op;
	uint32_t op0 = op >> 12, opa = (op >> 9) & 7, op1 = (op >> 6) & 7, opn = (op >> 3) & 7, opb = op & 7;
	uint32_t pc16 = (d->lpc + d->len) & 0xffff;
	int store = (op0 == 0x0d);
	int A, B = 3;          /* host regs for r0/r1 operands */
	int have_addr_const = 0; uint32_t addr_const = 0;
	int store_addr_dyn = 0;
	int bconst = 0; uint32_t bval = 0;    /* operand B is a constant (folded into the ALU op when encodable) */

	/* "pc = imm16": an absolute jump inside the code segment -> chainable static exit */
	if (op0 == 9 && opa == 7 && op1 == 4 && opn == 1 && !d->shift) {
		uint32_t target = (d->lpc & 0x3f0000) | d->imm;
		int idle = target <= d->lpc && idle_path(target, d->lpc);
		if (idle) jit_stats.idle_loops++;
#ifdef JIT_UC
		if (getenv("IDLEDBG") && target <= d->lpc && d->lpc - target < 16) fprintf(stderr, "pc=imm at %06x -> %06x idle %d\n", d->lpc, target, idle);
#endif
		exit_static(target, blk_cycles, idle);
		return 1;
	}

	int saved_a = 0;
	if (op1 == 3 && opa == opb && !store && op0 != 9 && op0 != 6) {
		/* MAME reads the destination before the address update */
		cpu_base(R12);
		str_imm(G(opa), R12, OFF_JTMP);
		saved_a = 1;
	}
	if (d->shift) {
		int rb = src_reg(opb, pc16, 3);
		cpu_base(1);
		ldr_imm(R12, 1, OFF_SB);
		if (op1 == 4) {
			MOVRS(0, rb, LSL, 16); MOVRS(0, 0, ASR, 12);
			dp_r(AL, ORR, 0, 0, 0, R12, LSL, 0);
			MOVRS(0, 0, ASR, opn - 3);
			dp_i(AL, AND, 0, R12, 0, 15);
			MOVRS(3, 0, LSL, 12); MOVRS(3, 3, LSR, 16);
		} else if (op1 == 5 && (opn & 4)) {
			dp_r(AL, ORR, 0, 0, R12, rb, LSL, 4);
			MOVRS(0, 0, LSR, opn - 3);
			dp_i(AL, AND, 0, R12, 0, 15);
			MOVRS(3, 0, LSR, 4);
		} else if (op1 == 5) {
			dp_r(AL, ORR, 0, 0, rb, R12, LSL, 16);
			MOVRS(0, 0, LSL, opn + 1);
			MOVRS(R12, 0, LSR, 16); dp_i(AL, AND, 0, R12, R12, 15);
			MOVRS(3, 0, LSL, 16); MOVRS(3, 3, LSR, 16);
		} else {
			dp_r(AL, ORR, 0, 0, R12, R12, LSL, 20);
			dp_r(AL, ORR, 0, 0, 0, rb, LSL, 4);
			if (opn & 4) { MOVRS(0, 0, LSR, opn - 3); dp_i(AL, AND, 0, R12, 0, 15); }
			else { MOVRS(0, 0, LSL, opn + 1); MOVRS(R12, 0, LSR, 20); dp_i(AL, AND, 0, R12, R12, 15); }
			MOVRS(3, 0, LSL, 12); MOVRS(3, 3, LSR, 16);
		}
		str_imm(R12, 1, OFF_SB);
	} else
	/* ---- operand B / address */
	{
	/* plain "ld rX, <mem>": load straight into the guest register */
	int direct = (op0 == 9 && opa < 6 && !saved_a);
	int dfl = d->mat || d->hostfl;
	switch (op1) {
	case 0:
		if (bp_fast) {
			/* guarded: [bp+imm] is RAM */
			dp_r(AL, MOV, 0, 2, 0, G(5), LSL, 1);
			ram_or(AL, 2);
			uint32_t off = (op & 0x3f) * 2;
			if (store) {
				int a = src_reg(opa, pc16, 1);
				emit(0xE1C000B0 | (2 << 16) | (a << 12) | ((off >> 4) << 8) | (off & 15));   /* strh a, [r2, #off] */
				return 0;
			}
			int rd = direct ? G(opa) : 3;
			emit(0xE1D000B0 | (2 << 16) | (rd << 12) | ((off >> 4) << 8) | (off & 15));      /* ldrh rd, [r2, #off] */
			if (direct) { if (dfl) mat_nz(rd); return 0; }
			break;
		}
		dp_i(AL, ADD, 0, 0, G(5), op & 0x3f);
		if (store) { store_addr_dyn = 2; break; }
		if (direct) { read_dyn_rd(G(opa), 1); if (dfl) mat_nz(G(opa)); return 0; }
		read_dyn_rd(3, 1);
		break;
	case 1:
		bconst = 1; bval = op & 0x3f;
		break;
	case 3:
		if (bp_fast && opn == 0 && opb == 5) {
			/* guarded: [bp] is RAM */
			if (RAMB) { dp_r(AL, ADD, 0, 0, G(5), G(5), LSL, 0); ram_or(AL, 0); }
			if (store) { int a = src_reg(opa, pc16, 1); if (RAMB) strh0c(AL, a, 0); else strh_rr(AL, a, G(5), G(5)); return 0; }
			int rd = direct ? G(opa) : 3;
			if (RAMB) ldrh0c(AL, rd, 0); else ldrh_rr(AL, rd, G(5), G(5));
			if (direct) { if (dfl) mat_nz(rd); return 0; }
			break;
		}
		if (!(opn & 4) && (opn & 3) != 3 && (store ? (opa != opb && opa < 7) : (direct || opa != opb))) {
			/* [rb], [rb--], [rb++]: access with rb itself, then update it (saves the address copy) */
			int ar = G(opb), mode = opn & 3;
			int upd = !(direct && !store && G(opa) == ar);     /* a load into rb overwrites the update */
			dp_i(AL, CMP, 1, 0, ar, 0x2800);
			if (RAMB) { dp_r(CC_, ADD, 0, 0, ar, ar, LSL, 0); ram_or(CC_, 0); }
			if (store) {
				int src = G(opa);
				if (RAMB) strh0c(CC_, src, 0); else strh_rr(CC_, src, ar, ar);
				if (ar >= 4 && ar <= 10 && src >= 4 && src <= 10) branch_to(CS_, wrt[ar][src], 1);
				else {
					branch_to(CS_, cold_addr(), 1);
					cold_begin();
					MOVR(0, ar);
					if (src != 1) MOVR(1, src);
					branch_to(AL, jit_cfg.h_write, 0);
					cold_end();
				}
			} else {
				int rd = direct ? G(opa) : 3;
				if (RAMB) ldrh0c(CC_, rd, 0); else ldrh_rr(CC_, rd, ar, ar);
				if (ar >= 4 && ar <= 10) branch_to(CS_, rdt[ar][rd], 1);
				else {
					branch_to(CS_, cold_addr(), 1);
					cold_begin();
					MOVR(0, ar);
					branch_to(AL, rd == 3 ? jit_cfg.h_read3 : rd_stub[rd], 0);
					cold_end();
				}
			}
			if (upd && mode == 1) { dp_i(AL, SUB, 1, ar, ar, 1); dp_i(MI, ADD, 0, ar, ar, 0x10000); }
			else if (upd && mode == 2) { dp_i(AL, ADD, 0, ar, ar, 1); dp_i(AL, BIC, 0, ar, ar, 0x10000); }
			if (store) return 0;
			if (direct) { if (dfl) mat_nz(G(opa)); return 0; }
			break;
		}
		gen_indirect_addr(opn, opb);
		if (store) { store_addr_dyn = 1; break; }
		if (direct) { read_dyn_rd(G(opa), 0); if (dfl) mat_nz(G(opa)); return 0; }
		read_dyn_rd(3, 0);
		break;
	case 4:
		if (opn == 0) { B = src_reg(opb, pc16, 3); }
		else if (opn == 1) { bconst = 1; bval = d->imm; }
		else if (opn == 2) {
			have_addr_const = 1; addr_const = d->imm;
			if (!store) {
				if (direct) { read_const_rd(G(opa), d->imm); if (dfl) mat_nz(G(opa)); return 0; }
				read_const3(d->imm);
			}
		}
		else { have_addr_const = 1; addr_const = d->imm; }
		break;
	case 7:
		have_addr_const = 1; addr_const = op & 0x3f;
		if (!store) {
			if (direct) { read_const_rd(G(opa), addr_const); if (dfl) mat_nz(G(opa)); return 0; }
			read_const3(addr_const);
		}
		break;
	}
	}

	/* ---- operand A */
	uint32_t ga = (op1 == 4 && opn >= 1 && !d->shift) ? opb : opa;
	/* (a dynamic store address stays in r0: A comes from a guest reg or scratch r2) */
	A = src_reg(ga, pc16, 2);
	if (saved_a) { cpu_base(2); ldr_imm(2, 2, OFF_JTMP); A = 2; }
	if (op1 == 4 && opn == 3 && !d->shift) {
		/* r1 = old r0 (guest[opa]); r0 = guest[opb] */
		B = src_reg(opa, pc16, 3);
	}

	/* ---- store */
	if (store) {
		if (store_addr_dyn) write_dyn_from(A, store_addr_dyn == 2);
		else write_const_from(A, addr_const);
		return 0;
	}

	int fl = d->mat || d->hostfl;
	int domat = d->mat;
	int res = 1;
	/* result register: write straight into the guest register when possible */
	int D = (opa < 6 && !(op1 == 4 && opn == 3 && !d->shift)) ? G(opa) : 0;
	int out = 0;
	if (bconst) {
		uint32_t e;
		int ok = 0;
		switch (op0) {
		case 0x0: case 0x2: case 0x4: ok = fl ? enc_imm(bval << 16, &e) : enc_imm(bval, &e); break;
		case 0x9: ok = 1; break;
		case 0x8: case 0xa: case 0xb: case 0xc: ok = enc_imm(bval, &e); break;
		}
		if (ok) {
			switch (op0) {
			case 0x0:
				if (fl) { MOVRS(R12, A, LSL, 16); dp_i(AL, ADD, 1, R12, R12, bval << 16); if (domat) mat_full(); MOVRS(D, R12, LSR, 16); }
				else { dp_i(AL, ADD, 0, D, A, bval); dp_i(AL, BIC, 0, D, D, 0x10000); }
				out = D; break;
			case 0x2:
				if (fl) { MOVRS(R12, A, LSL, 16); dp_i(AL, SUB, 1, R12, R12, bval << 16); if (domat) mat_full(); MOVRS(D, R12, LSR, 16); }
				else { dp_i(AL, SUB, 0, D, A, bval); mask16(D); }
				out = D; break;
			case 0x4:
				if (fl && cmp_zc_only(d) && enc_imm(bval, &e)) { dp_i(AL, CMP, 1, 0, A, bval); redo_cmp = 2; redo_a = A; redo_imm = bval; res = 0; break; }
				if (fl) { MOVRS(R12, A, LSL, 16); dp_i(AL, CMP, 1, 0, R12, bval << 16); if (domat) mat_full(); }
				res = 0; break;
			case 0x9: mov_imm(D, bval); if (d->hostfl) mat_nz(D); else if (fl) mat_nz_const(bval); out = D; break;
			case 0x8: dp_i(AL, EOR, 0, D, A, bval); if (fl) mat_nz(D); out = D; break;
			case 0xa: dp_i(AL, ORR, 0, D, A, bval); if (fl) mat_nz(D); out = D; break;
			case 0xb: dp_i(AL, AND, 0, D, A, bval); if (fl) mat_nz(D); out = D; break;
			case 0xc: if (fl) { dp_i(AL, AND, 0, 0, A, bval); mat_nz(0); } res = 0; break;
			}
			goto alu_done;
		}
		{
			/* 16-bit immediate as two 8-bit pieces (no constant register) */
			uint32_t lo = bval & 0xff, hi = bval & 0xff00, nlo = ~bval & 0xff, nhi = ~bval & 0xff00;
			int done = 1;
			switch (op0) {
			case 0x0: if (fl) { done = 0; break; } dp_i(AL, ADD, 0, D, A, lo); dp_i(AL, ADD, 0, D, D, hi); dp_i(AL, BIC, 0, D, D, 0x10000); break;
			case 0x2: if (fl) { done = 0; break; } dp_i(AL, SUB, 0, D, A, lo); dp_i(AL, SUB, 0, D, D, hi); mask16(D); break;
			case 0x8: dp_i(AL, EOR, 0, D, A, lo); dp_i(AL, EOR, 0, D, D, hi); if (fl) mat_nz(D); break;
			case 0xa: dp_i(AL, ORR, 0, D, A, lo); dp_i(AL, ORR, 0, D, D, hi); if (fl) mat_nz(D); break;
			case 0xb: dp_i(AL, BIC, 0, D, A, nlo); dp_i(AL, BIC, 0, D, D, nhi); if (fl) mat_nz(D); break;
			default: done = 0;
			}
			if (done) { out = D; goto alu_done; }
		}
		mov_imm(3, bval); B = 3;
	}
	switch (op0) {
	case 0x0:
		if (fl) { MOVRS(R12, A, LSL, 16); dp_r(AL, ADD, 1, R12, R12, B, LSL, 16); if (domat) mat_full(); MOVRS(D, R12, LSR, 16); }
		else { dp_r(AL, ADD, 0, D, A, B, LSL, 0); dp_i(AL, BIC, 0, D, D, 0x10000); }
		out = D;
		break;
	case 0x1:
	case 0x3:
		/* adc / sbc: r0 = A + B' + C with B' = B or ~B (16 bit) */
		if (op0 == 0x3) { dp_i(AL, EOR, 0, 3, B, 0xFF00); dp_i(AL, EOR, 0, 3, 3, 0xFF); B = 3; }
		dp_r(AL, MOV, 1, R12, 0, RSR, LSR, 7);           /* host C = guest C */
		dp_r(AL, ADC, 0, 0, A, B, LSL, 0);
		if (fl) {
			dp_i(AL, BIC, 0, RSR, RSR, 0x3C0);
			dp_i(AL, TST, 1, 0, 0, 0x10000); dp_i(NE, ORR, 0, RSR, RSR, 0x40);
			dp_i(AL, TST, 1, 0, 0, 0x8000);  dp_i(NE, ORR, 0, RSR, RSR, 0x200);
			dp_r(AL, MOV, 1, R12, 0, 0, LSL, 16); dp_i(EQ, ORR, 0, RSR, RSR, 0x100);
			dp_r(AL, EOR, 0, R12, A, B, LSL, 0);
			dp_r(AL, EOR, 0, R12, R12, 0, LSR, 1);
			dp_i(AL, TST, 1, 0, R12, 0x8000); dp_i(NE, ORR, 0, RSR, RSR, 0x80);
		}
		dp_i(AL, BIC, 0, 0, 0, 0x10000);
		break;
	case 0x2:
		if (fl) { MOVRS(R12, A, LSL, 16); dp_r(AL, SUB, 1, R12, R12, B, LSL, 16); if (domat) mat_full(); MOVRS(D, R12, LSR, 16); }
		else { dp_r(AL, SUB, 0, D, A, B, LSL, 0); mask16(D); }
		out = D;
		break;
	case 0x4:
		if (fl && cmp_zc_only(d)) { dp_r(AL, CMP, 1, 0, A, B, LSL, 0); redo_cmp = 1; redo_a = A; redo_b = B; res = 0; break; }
		if (fl) { MOVRS(R12, A, LSL, 16); dp_r(AL, CMP, 1, 0, R12, B, LSL, 16); if (domat) mat_full(); }
		res = 0;
		break;
	case 0x6: dp_i(AL, RSB, 0, D, B, 0); mask16(D); if (fl) mat_nz(D); out = D; break;
	case 0x8: dp_r(AL, EOR, 0, D, A, B, LSL, 0); if (fl) mat_nz(D); out = D; break;
	case 0x9: MOVR(D, B); if (fl) mat_nz(D); out = D; break;
	case 0xa: dp_r(AL, ORR, 0, D, A, B, LSL, 0); if (fl) mat_nz(D); out = D; break;
	case 0xb: dp_r(AL, AND, 0, D, A, B, LSL, 0); if (fl) mat_nz(D); out = D; break;
	case 0xc: if (fl) { dp_r(AL, AND, 0, 0, A, B, LSL, 0); mat_nz(0); } res = 0; break;
	}
alu_done:
	if (!res) return 0;

	if (op1 == 4 && opn == 3 && !d->shift) {
		write_const_from(out, addr_const);
		return 0;
	}
	if (opa < 6) { MOVR(G(opa), out); return 0; }
	if (opa == 6) {
		/* SR written: leave the block only if the code segment changed */
		MOVR(RSR, out);
		dp_i(AL, AND, 0, 1, RSR, 0x3f);
		dp_i(AL, CMP, 1, 0, 1, cur_cs);
		uint32_t *same = branch_fwd(EQ);
		mov_imm(0, (d->lpc + d->len) & 0xffff);
		exit_dynamic(blk_cycles);
		patch_here(same);
		return 0;
	}
	/* opa == 7: computed jump, keep CS */
	exit_dynamic(blk_cycles);
	return 1;
}

/* (cold) leave the block so the interpreter executes the instruction at lpc */
static void exit_interp(uint32_t lpc, int cycles_before)
{
	cpu_base(R12);
	dp_i(AL, MOV, 0, 1, 0, 1);
	str_imm(1, R12, OFF_IREQ);
	uint32_t cs = (lpc >> 16) & 0x3f;
	if (cs != cur_cs) { dp_i(AL, BIC, 0, RSR, RSR, 0x3f); if (cs) dp_i(AL, ORR, 0, RSR, RSR, cs); }
	mov_imm(0, lpc & 0xffff);
	mov_imm(1, cycles_before);
	branch_to(AL, epi_addr, 0);
}

static void gen_push_generic(dins_t *d)
{
	uint16_t op = d->op;
	uint32_t opa = (op >> 9) & 7, opn = (op >> 3) & 7, opb = op & 7;
	uint32_t pc16 = (d->lpc + 1) & 0xffff;
	uint32_t rr = opa;
	for (uint32_t i = 0; i < opn; i++, rr--) {
		uint32_t g = rr & 7;
		MOVR(0, G(opb));
		if (g == 7) mov_imm(1, pc16); else MOVR(1, G(g));
		write_dyn();
		dp_i(AL, SUB, 0, G(opb), G(opb), 1);
		mask16(G(opb));
	}
}


static void gen_push(dins_t *d)
{
	uint16_t op = d->op;
	uint32_t opa = (op >> 9) & 7, opn = (op >> 3) & 7, opb = op & 7;
	uint32_t pc16 = (d->lpc + 1) & 0xffff;
	int ok = opb < 6;
	for (uint32_t i = 0, rr = opa; i < opn; i++, rr--) if ((rr & 7) == opb) ok = 0;
	if (!ok) { gen_push_generic(d); return; }
	/* fast path: the whole range [sp-opn+1, sp] is RAM and sp-opn does not wrap */
	int sp = G(opb);
	dp_i(AL, SUB, 0, 0, sp, opn);
	dp_r(AL, CMP, 1, 0, 0, sp, LSL, 0);
	dp_i(LS_, CMP, 1, 0, sp, 0x2800);
	uint32_t *slow = branch_fwd(CS_);
	dp_r(AL, MOV, 0, 2, 0, sp, LSL, 1);
	ram_or(AL, 2);
	uint32_t rr = opa;
	for (uint32_t k = 0; k < opn; k++, rr--) {
		uint32_t g = rr & 7;
		int src = G(g);
		if (g == 7) { mov_imm(1, pc16); src = 1; }
		strh_neg(src, 2, 2 * k);
	}
	dp_i(AL, SUB, 0, sp, sp, opn);
	cold_begin();
	patch_here(slow);
	exit_interp(d->lpc, blk_cycles - d->cycles);
	cold_end();
}

static int gen_pop_generic(dins_t *d)
{
	uint16_t op = d->op;
	uint32_t opa = (op >> 9) & 7, opn = (op >> 3) & 7, opb = op & 7;
	uint32_t rr = opa;
	for (uint32_t i = 0; i < opn; i++) {
		++rr;
		dp_i(AL, ADD, 0, G(opb), G(opb), 1);
		dp_i(AL, BIC, 0, G(opb), G(opb), 0x10000);
		MOVR(0, G(opb));
		read_dyn();
		if (rr < 7) MOVR(G(rr), 0);
		else if (rr == 7) { exit_dynamic(blk_cycles); return 1; }
	}
	if (d->ends) { mov_imm(0, (d->lpc + 1) & 0xffff); exit_dynamic(blk_cycles); return 1; }
	return 0;
}

static int gen_pop(dins_t *d)
{
	uint16_t op = d->op;
	uint32_t opa = (op >> 9) & 7, opn = (op >> 3) & 7, opb = op & 7;
	int ok = opb < 6;
	for (uint32_t i = 0, rr = opa + 1; i < opn; i++, rr++) if (rr == opb || rr > 7) ok = 0;
	if (!ok) return gen_pop_generic(d);
	/* fast path: [sp+1, sp+opn] is RAM */
	int sp = G(opb);
	dp_i(AL, ADD, 0, 0, sp, opn);
	dp_i(AL, CMP, 1, 0, 0, 0x2800);
	uint32_t *slow = branch_fwd(CS_);
	dp_r(AL, MOV, 0, 2, 0, sp, LSL, 1);
	ram_or(AL, 2);
	int newpc = 0;
	uint32_t rr = opa;
	for (uint32_t k = 0; k < opn; k++) {
		++rr;
		if (rr < 7) ldrh_pos(G(rr), 2, 2 * (k + 1));
		else { ldrh_pos(0, 2, 2 * (k + 1)); newpc = 1; }
	}
	dp_i(AL, ADD, 0, sp, sp, opn);
	int ended = 0;
	if (newpc) { exit_dynamic(blk_cycles); ended = 1; }
	else if (d->ends) { mov_imm(0, (d->lpc + 1) & 0xffff); exit_dynamic(blk_cycles); ended = 1; }
	cold_begin();
	patch_here(slow);
	exit_interp(d->lpc, blk_cycles - d->cycles);
	cold_end();
	return ended;
}

static int gen_branch(dins_t *d)
{
	uint16_t op = d->op;
	uint32_t op0 = op >> 12;
	int32_t imm = op & 0x3f;
	uint32_t next = (d->lpc + 1) & 0x3fffff;
	uint32_t target = (((op >> 6) & 7) == 0 ? next + imm : next - imm) & 0x3fffff;
	int idle = ((op >> 6) & 7) == 1 && imm <= 16 && (unsp_is_idle_loop(d->lpc, target) || idle_path(target, d->lpc));
	if (idle) jit_stats.idle_loops++;
	if (op0 == 14) { exit_static(target, blk_cycles + 4, idle); return 1; }
	int cond;
	if (d->fused) {
		/* host flags of the preceding add/sub/cmp are still valid */
		static const uint8_t hc[14] = { 3, 2, 10, 11, 1, 0, 5, 4, 9, 8, 13, 12, 7, 6 };
		branch_to(hc[op0], cold_addr(), 0);      /* taken: cold exit */
		cold_begin();
		if (redo_cmp == 1) { MOVRS(R12, redo_a, LSL, 16); dp_r(AL, CMP, 1, 0, R12, redo_b, LSL, 16); }
		else if (redo_cmp == 2) { MOVRS(R12, redo_a, LSL, 16); dp_i(AL, CMP, 1, 0, R12, redo_imm << 16); }
		redo_cmp = 0;
		mat_full();                                  /* the target expects guest flags */
		exit_static(target, blk_cycles + 4, idle);
		cold_end();
		if (d->mat_after) mat_full();
		blk_cycles += 2;
		return 0;
	}
	switch (op0) {
	case 0: dp_i(AL, TST, 1, 0, RSR, 0x40); cond = EQ; break;
	case 1: dp_i(AL, TST, 1, 0, RSR, 0x40); cond = NE; break;
	case 2: dp_i(AL, TST, 1, 0, RSR, 0x80); cond = EQ; break;
	case 3: dp_i(AL, TST, 1, 0, RSR, 0x80); cond = NE; break;
	case 4: dp_i(AL, TST, 1, 0, RSR, 0x100); cond = EQ; break;
	case 5: dp_i(AL, TST, 1, 0, RSR, 0x100); cond = NE; break;
	case 6: dp_i(AL, TST, 1, 0, RSR, 0x200); cond = EQ; break;
	case 7: dp_i(AL, TST, 1, 0, RSR, 0x200); cond = NE; break;
	case 8: dp_i(AL, AND, 0, R12, RSR, 0x140); dp_i(AL, CMP, 1, 0, R12, 0x40); cond = NE; break;
	case 9: dp_i(AL, AND, 0, R12, RSR, 0x140); dp_i(AL, CMP, 1, 0, R12, 0x40); cond = EQ; break;
	case 10: dp_i(AL, TST, 1, 0, RSR, 0x180); cond = NE; break;
	case 11: dp_i(AL, TST, 1, 0, RSR, 0x180); cond = EQ; break;
	case 12: dp_r(AL, EOR, 0, R12, RSR, RSR, LSL, 2); dp_i(AL, TST, 1, 0, R12, 0x200); cond = EQ; break;
	default: dp_r(AL, EOR, 0, R12, RSR, RSR, LSL, 2); dp_i(AL, TST, 1, 0, R12, 0x200); cond = NE; break;
	}
	branch_to(cond, cold_addr(), 0);           /* taken: cold exit */
	cold_begin();
	exit_static(target, blk_cycles + 4, idle);
	cold_end();
	blk_cycles += 2;
	return 0;
}

static void gen_call(dins_t *d)
{
	uint32_t ret = (d->lpc + 2) & 0x3fffff;
	/* push pc, push sr (fast path when [sp-1, sp] is RAM and sp-2 does not wrap) */
	dp_i(AL, SUB, 0, 0, G(0), 2);
	dp_r(AL, CMP, 1, 0, 0, G(0), LSL, 0);
	dp_i(LS_, CMP, 1, 0, G(0), 0x2800);
	uint32_t *slow = branch_fwd(CS_);
	dp_r(AL, MOV, 0, 2, 0, G(0), LSL, 1);
	ram_or(AL, 2);
	mov_imm(1, ret & 0xffff);
	strh_neg(1, 2, 0);
	strh_neg(RSR, 2, 2);
	dp_i(AL, SUB, 0, G(0), G(0), 2);
	cold_begin();
	patch_here(slow);
	exit_interp(d->lpc, blk_cycles - d->cycles);
	cold_end();
	uint32_t *adr = 0;
	if (jit_cfg.chain) {
		/* return address stack: remember (return lpc, continuation stub) */
		cpu_base(R12);
		ldr_imm(2, R12, OFF_RASIDX);
		dp_i(AL, ADD, 0, 2, 2, 1);
		dp_i(AL, AND, 0, 2, 2, 15);
		str_imm(2, R12, OFF_RASIDX);
		dp_r(AL, ADD, 0, 1, R12, 2, LSL, 3);
		mov_imm(3, ret);
		str_imm(3, 1, OFF_RAS);
		adr = cp; emit(0);                         /* add r3, pc, #(cont - .-8) */
		str_imm(3, 1, OFF_RAS + 4);
	}
	exit_static(((uint32_t)(d->op & 0x3f) << 16) | d->imm, blk_cycles, 0);
	if (adr) {
		uint32_t off = (uint32_t)((uint8_t *)cp - (uint8_t *)adr) - 8, e;
		if (!enc_imm(off, &e)) { jit_stats.errors++; e = 0; }
		*adr = 0xE28F3000 | e;
		branch_to(AL, link_addr, 1);               /* continuation: links to the return block */
		emit(ret);
	}
}

/* which guest flags may be read by the straight-line code starting at lpc before being overwritten? */
static void flags_live_after(uint32_t lpc, int *nz, int *cs)
{
	int need_nz = 0, need_cs = 0, done_nz = 0, done_cs = 0;
	for (int k = 0; k < 8; k++) {
		dins_t t;
		if (!decode(lpc, &t)) break;
		if (t.fr) { if (!done_nz) need_nz = 1; if (!done_cs) need_cs = 1; break; }
		if (t.fw == FW_NZSC || t.fw == FW_SR) { done_nz = done_cs = 1; }
		else if (t.fw == FW_NZ) done_nz = 1;
		if (done_nz && done_cs) break;
		if (t.ends || t.kind == K_BRANCH) break;
		lpc = (lpc + t.len) & 0x3fffff;
	}
	*nz = need_nz || !done_nz;
	*cs = need_cs || !done_cs;
}

#define MAX_BLOCK 32
static dins_t dbuf[MAX_BLOCK];

__attribute__((noinline)) static uint32_t compile(uint32_t lpc)
{
	int n = 0;
	uint32_t a = lpc;
	if (spg.extram && lpc >= 0x3e0000) return JIT_INTERP;     /* code in RAM: interpret */
	while (n < MAX_BLOCK) {
		if (!decode(a, &dbuf[n])) break;
		a = (a + dbuf[n].len) & 0x3fffff;
		n++;
		if (dbuf[n - 1].ends) break;
	}
	if (n == 0) return JIT_INTERP;
	/* room for this block's hot code plus at least two more cold chunks */
	if ((uint8_t *)cp + 4096 + 2 * COLD_CHUNK > (uint8_t *)cold_bottom) {
		jit_flush();
	}
	cold_sync = cold_cp;
	/* flag liveness (backward); at the block end look into the code that follows */
	int live_nz = 1, live_cs = 1;
	{
		dins_t *last = &dbuf[n - 1];
		uint32_t op = last->op, op0 = op >> 12, opa = (op >> 9) & 7, op1 = (op >> 6) & 7, opn = (op >> 3) & 7;
		int known = 0; uint32_t next = 0;
		if (!last->ends) { known = 1; next = a; }
		else if (last->kind == K_BRANCH && op0 == 14) {
			uint32_t nx = (last->lpc + 1) & 0x3fffff;
			next = (op1 == 0 ? nx + (op & 0x3f) : nx - (op & 0x3f)) & 0x3fffff; known = 1;
		} else if (last->kind == K_ALU && op0 == 9 && opa == 7 && op1 == 4 && opn == 1 && !last->shift) {
			next = (last->lpc & 0x3f0000) | last->imm; known = 1;
		}
		if (known) flags_live_after(next, &live_nz, &live_cs);
	}
	for (int i = n - 1; i >= 0; i--) {
		dins_t *d = &dbuf[i];
		d->mat = 0;
		d->mat_after = live_nz || live_cs;     /* flags needed after this instruction */
		if (d->fw == FW_NZSC) { d->mat = live_nz || live_cs; live_nz = live_cs = 0; }
		else if (d->fw == FW_NZ) { d->mat = live_nz; live_nz = 0; }
		else if (d->fw == FW_SR) { live_nz = live_cs = 0; }
		if (d->fr) live_nz = live_cs = 1;
	}
	/* compare/add/sub directly followed by a conditional branch: branch on the host flags */
	for (int i = 0; i + 1 < n; i++) {
		dins_t *p = &dbuf[i], *b = &dbuf[i + 1];
		uint32_t op0 = p->op >> 12, op1 = (p->op >> 6) & 7, opn = (p->op >> 3) & 7;
		b->fused = 0;
		if (p->kind == K_ALU && p->fw == FW_NZSC && p->mat && !p->shift && (op0 == 0 || op0 == 2 || op0 == 4) &&
		    !(op1 == 4 && opn == 3) && b->kind == K_BRANCH && (b->op >> 12) < 14) {
			p->mat = 0;
			p->hostfl = 1;
			b->fused = 1;
		}
	}

	uint32_t *start = cp;
	cur_cs = (lpc >> 16) & 0x3f;
	blk_cycles = 0;
	/* entry from the dispatcher (cold): prologue, then "b body" at BODY_OFF; chained exits go straight to the body */
	cold_begin();
	uint32_t *entry = cp;
	emit(0xE92D4FF8);                 /* push {r3-r11, lr} */
	cpu_base(R12);
	ldr_imm(RIC, R12, OFF_ICOUNT);
	dp_i(AL, ADD, 0, R12, R12, OFF_R(0));
	emit(0xE89C07F0);                 /* ldmia r12, {r4-r10} */
	branch_to(AL, taddr(start), 0);
	cold_end();
	int ended = 0;
	bp_fast = 0; redo_cmp = 0;
	for (int i = 0; i < n && !ended; i++) {
		dins_t *d = &dbuf[i];
		if (!bp_fast && is_bp_access(d)) {
			/* guard: bp + (largest offset used until bp changes) must stay inside RAM */
			uint32_t maxoff = 0;
			for (int k = i; k < n; k++) {
				if (is_bp_access(&dbuf[k]) && bp_off(&dbuf[k]) > maxoff) maxoff = bp_off(&dbuf[k]);
				if (writes_bp(&dbuf[k]) || dbuf[k].ends) break;
			}
			dp_i(AL, ADD, 0, 0, G(5), maxoff);
			dp_i(AL, CMP, 1, 0, 0, 0x2800);
			branch_to(CS_, cold_addr(), 0);
			cold_begin();
			/* outside RAM: let the interpreter execute this instruction */
			cpu_base(R12);
			dp_i(AL, MOV, 0, 1, 0, 1);
			str_imm(1, R12, OFF_IREQ);
			{
				uint32_t cs = (d->lpc >> 16) & 0x3f;
				if (cs != cur_cs) { dp_i(AL, BIC, 0, RSR, RSR, 0x3f); if (cs) dp_i(AL, ORR, 0, RSR, RSR, cs); }
				mov_imm(0, d->lpc & 0xffff);
				mov_imm(1, blk_cycles);
				branch_to(AL, epi_addr, 0);
			}
			cold_end();
			bp_fast = 1;
		}
		blk_cycles += d->cycles;
		next_ins = (i + 1 < n) ? &dbuf[i + 1] : 0;
		switch (d->kind) {
		case K_ALU: ended = gen_alu(d); break;
		case K_PUSH: gen_push(d); break;
		case K_POP: ended = gen_pop(d); break;
		case K_BRANCH: ended = gen_branch(d); break;
		case K_CALL: gen_call(d); ended = 1; break;
		case K_MUL: {
			uint32_t ra = 4 + ((d->op >> 9) & 7), rb = 4 + (d->op & 7);
			if (d->op & 0x0100) emit(0xE1620080 | (rb << 8) | ra);        /* smulbb r2, ra, rb */
			else {
				emit(0xE1A02800 | rb);                                    /* mov r2, rb, lsl #16 */
				emit(0xE1A02842);                                         /* mov r2, r2, asr #16 */
				emit(0xE0020290 | ra);                                    /* mul r2, ra, r2 */
			}
			emit(0xE1A08822);                                             /* mov r8, r2, lsr #16 (R4) */
			emit(0xE1A07802);                                             /* mov r7, r2, lsl #16 */
			emit(0xE1A07827);                                             /* mov r7, r7, lsr #16 (R3) */
			break;
		}
		case K_JMPF: exit_static(((uint32_t)(d->op & 0x3f) << 16) | d->imm, blk_cycles, 0); ended = 1; break;
		}
		if (writes_bp(d)) bp_fast = 0;
	}
	if (!ended) exit_static(a, blk_cycles, 0);
	bp_fast = 0;
	jit_cfg.sync_code(start, (uint8_t *)cp - (uint8_t *)start);
	sync_range(cold_sync, cold_cp);
	cold_sync = cold_cp;
	jit_stats.blocks++;
#ifdef JIT_UC
	{ extern uint8_t jit_blk_nops[]; jit_blk_nops[((uint8_t *)entry - (uint8_t *)jit_cfg.code_host) >> 2] = n; }
#endif
	jit_stats.guest_ops += n;
	jit_stats.code_bytes = (uint8_t *)cp - (uint8_t *)jit_cfg.code_host;
	jit_stats.cold_bytes = (uint8_t *)cold_endp - (uint8_t *)cold_bottom;
	return taddr(entry);
}

static void ldr_pcrel(int rd, const uint32_t *lit)
{
	int32_t off = (int32_t)taddr(lit) - (int32_t)(taddr(cp) + 8);
	if (off >= 0) emit(0xE59F0000 | (rd << 12) | off);
	else emit(0xE51F0000 | (rd << 12) | (-off));
}

static void store_regs_and_return(void)
{
	cpu_base(R12);
	str_imm(RIC, R12, OFF_ICOUNT);
	dp_i(AL, ADD, 0, R12, R12, OFF_R(0));
	emit(0xE88C07F0);                 /* stmia r12, {r4-r10} */
	emit(0xE8BD8FF8);                 /* pop {r3-r11, pc} */
}

static void emit_stubs(void)
{
	cp = jit_cfg.code_host;
	uint32_t *lit_htab = cp; emit((uint32_t)(uintptr_t)jit_cfg.htab_target);

	/* slow-path reads delivering into r4..r9 */
	for (int r = 4; r <= 9; r++) {
		if (jit_cfg.h_readn[r]) { rd_stub[r] = jit_cfg.h_readn[r]; continue; }
		rd_stub[r] = taddr(cp);
		emit(0xE92D4004);                 /* push {r2, lr} (keeps 8-byte stack alignment) */
		call(jit_cfg.h_read3);
		MOVR(r, 3);
		emit(0xE8BD8004);                 /* pop {r2, pc} */
	}
	{
		uint32_t *save_cp = cp, *ch = jit_cfg.code_host, ct = jit_cfg.code_target;
		int ext = jit_cfg.thunk_host && jit_cfg.thunk_size >= THUNK_BYTES;
		if (ext) { jit_cfg.code_host = jit_cfg.thunk_host; jit_cfg.code_target = jit_cfg.thunk_target; cp = jit_cfg.thunk_host; }
		for (int r = 4; r <= 10; r++) { wr_from[r] = taddr(cp); MOVR(1, r); branch_to(AL, jit_cfg.h_write, 0); }
		for (int a = 4; a <= 10; a++)
			for (int d = 3; d <= 9; d++) { rdt[a][d] = taddr(cp); MOVR(0, a); branch_to(AL, d == 3 ? jit_cfg.h_read3 : rd_stub[d], 0); }
		for (int a = 4; a <= 10; a++)
			for (int r = 4; r <= 10; r++) { wrt[a][r] = taddr(cp); MOVR(0, a); branch_to(AL, wr_from[r], 0); }
		if (ext) {
			jit_cfg.sync_code(jit_cfg.thunk_host, THUNK_BYTES);
			jit_cfg.code_host = ch; jit_cfg.code_target = ct; cp = save_cp;
		}
	}

	/* r0 = pc16, r1 = cycles */
	epi_addr = taddr(cp);
	cpu_base(R12);
	str_imm(0, R12, OFF_R(7));
	dp_r(AL, SUB, 0, RIC, RIC, 1, LSL, 0);
	store_regs_and_return();

	/* idle: additionally clamps icount to <= 0 */
	epi_idle_addr = taddr(cp);
	cpu_base(R12);
	str_imm(0, R12, OFF_R(7));
	dp_r(AL, SUB, 0, RIC, RIC, 1, LSL, 0);
	dp_i(AL, CMP, 1, 0, RIC, 0);
	dp_i(GT, MOV, 0, RIC, 0, 0);
	store_regs_and_return();

	/* r0 = pc16, cycles already accounted */
	epi_nocyc_addr = taddr(cp);
	cpu_base(R12);
	str_imm(0, R12, OFF_R(7));
	epi_regs_addr = taddr(cp);
	store_regs_and_return();

	/* dynamic exit: r0 = pc16, r1 = cycles; try the block hash directly */
	dyn_addr = taddr(cp);
	cpu_base(R12);
	str_imm(0, R12, OFF_R(7));
	dp_r(AL, SUB, 1, RIC, RIC, 1, LSL, 0);
	branch_to(LE_, epi_regs_addr, 0);
	dp_i(AL, AND, 0, 1, RSR, 0x3f);
	dp_r(AL, ORR, 0, 0, 0, 1, LSL, 16);            /* r0 = lpc */
	/* return address stack hit? */
	ldr_imm(2, R12, OFF_RASIDX);
	dp_r(AL, ADD, 0, 3, R12, 2, LSL, 3);
	ldr_imm(1, 3, OFF_RAS);
	dp_r(AL, CMP, 1, 0, 1, 0, LSL, 0);
	{
		uint32_t *miss = branch_fwd(NE);
		dp_i(AL, SUB, 0, 2, 2, 1);
		dp_i(AL, AND, 0, 2, 2, 15);
		str_imm(2, R12, OFF_RASIDX);
		ldr_imm(15, 3, OFF_RAS + 4);
		patch_here(miss);
	}
	/* level-1 dispatch cache in DTCM (direct mapped, body addresses) */
	dp_r(AL, EOR, 0, 1, 0, 0, LSR, 8);
	dp_i(AL, AND, 0, 1, 1, 127);
	dp_r(AL, ADD, 0, 3, R12, 1, LSL, 3);
	ldr_imm(2, 3, OFF_DC);
	dp_r(AL, CMP, 1, 0, 2, 0, LSL, 0);
	emit(0x05900000 | (3 << 16) | (15 << 12) | (OFF_DC + 4));    /* ldreq pc, [r3, #OFF_DC+4] */
	dp_r(AL, EOR, 0, 1, 0, 0, LSR, HASH_BITS);
	MOVRS(1, 1, LSL, 32 - HASH_BITS);
	MOVRS(1, 1, LSR, 32 - HASH_BITS);              /* r1 = set */
	ldr_pcrel(2, lit_htab);
	dp_r(AL, ADD, 0, 2, 2, 1, LSL, 5);             /* 4 ways * 8 bytes */
	dp_i(AL, ADD, 0, 0, 0, 1);                     /* key = lpc + 1 */
	uint32_t *hits[WAYS];
	for (int w = 0; w < WAYS; w++) {
		ldr_imm(3, 2, w * 8);
		dp_r(AL, CMP, 1, 0, 3, 0, LSL, 0);
		emit(0x05900000 | (2 << 16) | (3 << 12) | (w * 8 + 4));   /* ldreq r3, [r2, #w*8+4] */
		hits[w] = branch_fwd(EQ);
	}
	branch_to(AL, epi_regs_addr, 0);
	for (int w = 0; w < WAYS; w++) patch_here(hits[w]);
	/* hit: r3 = code */
	dp_i(AL, CMP, 1, 0, 3, 1);                     /* JIT_INTERP */
	branch_to(EQ, epi_regs_addr, 0);
	dp_i(AL, ADD, 0, 3, 3, BODY_OFF);
	/* follow the entry stub's "b body" */
	ldr_imm(1, 3, 0);
	MOVRS(1, 1, LSL, 8);
	dp_r(AL, ADD, 0, 3, 3, 1, ASR, 6);
	dp_i(AL, ADD, 0, 3, 3, 8);
	/* fill the level-1 cache: r0 = lpc + 1 */
	dp_i(AL, SUB, 0, 0, 0, 1);
	dp_r(AL, EOR, 0, 1, 0, 0, LSR, 8);
	dp_i(AL, AND, 0, 1, 1, 127);
	dp_r(AL, ADD, 0, 2, R12, 1, LSL, 3);
	str_imm(0, 2, OFF_DC);
	str_imm(3, 2, OFF_DC + 4);
	emit(0xE12FFF13);                              /* bx r3 */

	/* link stub: lr = &literal(target lpc), site = lr - 4 */
	link_addr = taddr(cp);
	dp_i(AL, SUB, 0, 0, 14, 4);
	ldr_imm(1, 14, 0);
	branch_to(AL, jit_cfg.h_link, 1);
	dp_i(AL, CMP, 1, 0, 0, 0);
	emit(0x112FFF10);                              /* bxne r0 */
	branch_to(AL, epi_regs_addr, 0);

	jit_cfg.sync_code(jit_cfg.code_host, (uint8_t *)cp - (uint8_t *)jit_cfg.code_host);
}

void *jit_htab_host(void) { return htab; }
uint32_t jit_htab_size(void) { return sizeof(htab); }
uint32_t jit_dyn_addr(void) { return dyn_addr; }

static void sync_range(uint32_t *a, uint32_t *b) { if (b > a) jit_cfg.sync_code(a, (uint8_t *)b - (uint8_t *)a); }

void jit_flush(void)
{
	memset(htab, 0, sizeof(htab));
	memset(cpu.ras, 0xff, sizeof(cpu.ras));
	memset(cpu.dcache, 0xff, sizeof(cpu.dcache));
	emit_stubs();
	cold_bottom = (uint32_t *)((uint8_t *)cold_endp - COLD_CHUNK);
	cold_cp = cold_sync = cold_bottom;
	cold_lim = cold_endp;
	cend = cold_bottom;
	jit_stats.flushes++;
}

void jit_init(void)
{
	jit_cfg.htab_target = jit_cfg.htab_target ? jit_cfg.htab_target : (uint32_t)(uintptr_t)htab;
	for (int f = 0; f < 16; f++) {
		int n = (f >> 3) & 1, z = (f >> 2) & 1, c = (f >> 1) & 1, v = f & 1;
		cpu.flagtab[f] = (n << 3) | (z << 2) | ((n ^ v) << 1) | c;
	}
	cold_endp = (uint32_t *)((uint8_t *)jit_cfg.code_host + (jit_cfg.code_size & ~(COLD_CHUNK - 1)));
	cold_start = cold_endp;
	jit_flush();
	jit_stats.flushes = 0;
}

/* ------------------------------------------------------------ dispatcher */

ITCM_CODE uint32_t jit_lookup(uint32_t lpc)
{
	uint32_t h = (lpc ^ (lpc >> HASH_BITS)) & ((1 << HASH_BITS) - 1);
	hent_t *e = &htab[h * WAYS];
	for (int w = 0; w < WAYS; w++) if (e[w].lpc == lpc + 1) return e[w].code;
	uint32_t code = compile(lpc);
#ifdef JIT_UC
	{ extern void jit_note_compile(uint32_t); jit_note_compile(lpc); }
#endif
	e = &htab[h * WAYS];                             /* (table may have been flushed) */
	{
		int w = 0;
		while (w < WAYS && e[w].lpc) w++;            /* free way first */
		if (w == WAYS) w = hrr[h]++ & (WAYS - 1);
		e += w;
	}
	e->lpc = lpc + 1;
	e->code = code;
	return code;
}

/* called from the link stub: resolve the target of a static exit and patch it */
/* body address of a block: the entry stub ends with "b body" at BODY_OFF */
static uint32_t jit_body(uint32_t code)
{
	uint32_t ins = *(uint32_t *)((uint8_t *)jit_cfg.code_host + (code + BODY_OFF - jit_cfg.code_target));
	return code + BODY_OFF + 8 + ((int32_t)(ins << 8) >> 6);
}

uint32_t jit_link_c(uint32_t site, uint32_t lpc)
{
	uint32_t fl = jit_stats.flushes;
	uint32_t code = jit_lookup(lpc);
	jit_stats.links++;
	if (code == JIT_INTERP) { cpu.r[R_PC] = lpc & 0xffff; return 0; }
	if (jit_stats.flushes == fl) {
		uint32_t *host = (uint32_t *)((uint8_t *)jit_cfg.code_host + (site - jit_cfg.code_target));
		int32_t off = ((int32_t)jit_body(code) - (int32_t)(site + 8)) >> 2;
		*host = 0xEA000000 | (off & 0xFFFFFF);
		jit_cfg.sync_code(host, 4);
	}
	return jit_body(code);
}

#ifdef SPG_3DS_FIXED
int jit_disabled;      /* 1: plain interpreter (3DS without executable memory) */
#endif
ITCM_CODE void unsp_run(void)
{
#ifdef SPG_3DS_FIXED
	if (jit_disabled) {
		while (cpu.icount > 0) if (!unsp_step() && cpu.sirq) unsp_check_irqs();
		return;
	}
#endif
	for (;;) {
		if (cpu.irq_steal) { cpu.icount += cpu.irq_steal; cpu.irq_steal = 0; }
		if (cpu.icount <= 0) break;
		if (cpu.interp_req) { cpu.interp_req = 0; unsp_step(); jit_stats.interp_ops++; continue; }
		if (cpu.sirq) { uint32_t pc0 = cpu.r[R_PC]; unsp_check_irqs(); if (cpu.r[R_PC] == pc0) jit_stats.irq_spin++; }
		uint32_t lpc = ((cpu.r[R_SR] & 0x3f) << 16) | cpu.r[R_PC];
		if (lpc < 0x4000) {
#ifdef JIT_INTERP_HIST
			jit_interp_hist(lpc);
#endif
			unsp_step(); jit_stats.interp_ops++; continue;
		}
		uint32_t code = jit_lookup(lpc);
		if (code == JIT_INTERP) {
			jit_stats.interp_ops++;
#ifdef JIT_INTERP_HIST
			jit_interp_hist(lpc);
#endif
			unsp_step();
			continue;
		}
		jit_cfg.run_block(code);
		jit_stats.block_runs++;
	}
}
