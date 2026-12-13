// license:GPL-2.0+
// copyright-holders:Segher Boessenkool, Ryan Holtz, David Haywood, Team Europe
// u'nSP CPU core derived from MAME (GPL-2.0+)
/*
 * u'nSP CPU interpreter (ISA 1.0/1.1 + commonly used 1.2 ops)
 * Port of MAME's unsp core (GPL-2.0+), restructured for speed on ARMv5.
 */
#include "spg.h"

#ifdef JIT_UC
unsp_t cpu __attribute__((aligned(4096)));
#elif !defined(SPG_3DS_FIXED)
unsp_t cpu __attribute__((section(".dtcm_cpu")));
#endif

#define SR   cpu.r[R_SR]
#define PC   cpu.r[R_PC]
#define F_N  0x0200
#define F_Z  0x0100
#define F_S  0x0080
#define F_C  0x0040

static inline uint16_t RD(uint32_t a)
{
	a &= 0x3fffff;
	if (__builtin_expect(a >= 0x4000, 1)) return rom_rd(a);
	if (a < 0x2800) return spgm.ram[a];
	return spg_read(a);
}

static inline void WR(uint32_t a, uint16_t d)
{
	a &= 0x3fffff;
	if (a < 0x2800) { spgm.ram[a] = d; return; }
	if (a < 0x4000 || a >= 0x3e0000) spg_write(a, d);
}

#define LPC()        (((SR & 0x3f) << 16) | PC)
#define LREG(reg)    (((SR << 6) & 0x3f0000) | cpu.r[reg])

static inline void add_lpc(int32_t off)
{
	uint32_t n = LPC() + off;
	PC = n & 0xffff;
	SR = (SR & 0xffc0) | ((n >> 16) & 0x3f);
}

static inline uint16_t fetch(void)
{
	uint16_t v = RD(LPC());
	add_lpc(1);
	return v;
}

static inline void push(uint32_t v, uint32_t *reg)
{
	WR(*reg, (uint16_t)v);
	*reg = (uint16_t)(*reg - 1);
}

static inline uint16_t pop(uint32_t *reg)
{
	*reg = (uint16_t)(*reg + 1);
	return RD(*reg);
}

static inline void nz(uint32_t v)
{
	SR &= ~(F_N | F_Z);
	if (v & 0x8000) SR |= F_N;
	if (!(v & 0xffff)) SR |= F_Z;
}

static inline void nzsc(uint32_t v, uint32_t r0, uint32_t r1)
{
	uint32_t s = SR & ~(F_N | F_Z | F_S | F_C);
	if (((v >> 16) & 1) != (((r0 ^ r1) >> 15) & 1)) s |= F_S;
	if (v & 0x8000) s |= F_N;
	if (!(v & 0xffff)) s |= F_Z;
	if (v & 0x10000) s |= F_C;
	SR = s;
}

static uint16_t get_fr(void)
{
	return (cpu.aq << 14) | (cpu.bnk << 13) | (cpu.fra << 12) | (cpu.fir_move << 11) |
		(cpu.sb << 7) | (cpu.enable_fiq << 6) | (cpu.enable_irq << 5) | (cpu.ine << 4) | cpu.pri;
}

static void swap_bank(void)
{
	for (int i = 0; i < 4; i++) {
		uint32_t t = cpu.r[R_R1 + i]; cpu.r[R_R1 + i] = cpu.secbank[i]; cpu.secbank[i] = t;
	}
}

static void set_fr(uint16_t fr)
{
	cpu.aq = (fr >> 14) & 1;
	uint32_t nb = (fr >> 13) & 1;
	if (nb != cpu.bnk) swap_bank();
	cpu.bnk = nb;
	cpu.fra = (fr >> 12) & 1;
	cpu.fir_move = (fr >> 11) & 1;
	cpu.sb = (fr >> 7) & 0xf;
	cpu.enable_fiq = (fr >> 6) & 1;
	cpu.enable_irq = (fr >> 5) & 1;
	cpu.ine = (fr >> 4) & 1;
	cpu.pri = fr & 0xf;
}

void unsp_reset(void)
{
	for (int i = 0; i < 8; i++) cpu.r[i] = 0;
	PC = RD(0xfff7);
	cpu.enable_irq = cpu.enable_fiq = 0;
	cpu.fir_move = 1;
	cpu.sb = cpu.aq = cpu.fra = cpu.bnk = cpu.ine = 0;
	cpu.pri = 8;
	cpu.fiq = cpu.irq = cpu.sirq = 0;
}

void unsp_set_irq(int line, int state)
{
	/* line 0 = FIQ, 1..8 = IRQ0..IRQ7 */
	if (state) cpu.sirq |= 1u << line;
	else cpu.sirq &= ~(1u << line);
}

ITCM_FN static void check_irqs(void)
{
	uint32_t s = cpu.sirq;
	int line = __builtin_ctz(s);
	if (line == 0) {
		if (!cpu.enable_fiq || cpu.fiq) return;
		cpu.fiq = 1;
		push(PC, &cpu.r[R_SP]);
		push(SR, &cpu.r[R_SP]);
		PC = RD(0xfff6);
		SR = 0;
		return;
	}
	line -= 1;
	if ((cpu.ine == 0 && cpu.irq == 1) || cpu.pri <= (uint32_t)line || !cpu.enable_irq)
		return;
	cpu.irq = 1;
	push(PC, &cpu.r[R_SP]);
	push(SR, &cpu.r[R_SP]);
	if (cpu.ine) {
		push(get_fr(), &cpu.r[R_SP]);
		cpu.pri = line;
	}
	PC = RD(0xfff8 + line);
	SR = 0;
}

static void muls_ss(uint32_t rd, uint32_t rs, uint32_t size)
{
	uint32_t rdv = cpu.r[rd], rsv = cpu.r[rs];
	int64_t lres = 0;
	uint16_t values[16];
	for (uint32_t i = 0; i < size; i++) {
		values[i] = RD(rdv + i);
		uint16_t rhs = RD(rsv + i);
		uint32_t tres = (uint32_t)values[i] * rhs;
		if (values[i] & 0x8000) tres -= (uint32_t)rhs << 16;
		if (rhs & 0x8000) tres -= (uint32_t)values[i] << 16;
		lres += (int64_t)(int32_t)tres;
	}
	cpu.sb = 0;
	if (cpu.fir_move)
		for (uint32_t i = size - 1; i > 0; i--) WR(rdv + i, values[i - 1]);
	cpu.r[rd] = (uint16_t)(cpu.r[rd] + size);
	cpu.r[rs] = (uint16_t)(cpu.r[rs] + size);
	cpu.r[R_R4] = (uint16_t)(lres >> 16);
	cpu.r[R_R3] = (uint16_t)lres;
}

static inline void bitop_reg(uint32_t rd, uint32_t bitop, uint32_t offset)
{
	SR &= ~F_Z;
	if (!((cpu.r[rd] >> offset) & 1)) SR |= F_Z;
	switch (bitop) {
	case 1: cpu.r[rd] |= 1u << offset; break;
	case 2: cpu.r[rd] &= ~(1u << offset); break;
	case 3: cpu.r[rd] ^= 1u << offset; break;
	}
}

static inline void bitop_mem(uint32_t addr, uint32_t bitop, uint32_t offset)
{
	uint16_t orig = RD(addr);
	SR &= ~F_Z;
	if (!((orig >> offset) & 1)) SR |= F_Z;
	switch (bitop) {
	case 1: WR(addr, orig | (1u << offset)); break;
	case 2: WR(addr, orig & ~(1u << offset)); break;
	case 3: WR(addr, orig ^ (1u << offset)); break;
	}
}

static void exec_exxx(uint16_t op)
{
	uint32_t rd = (op >> 9) & 7;
	if ((op & 0xf1c8) == 0xe000) { bitop_reg(rd, (op >> 4) & 3, cpu.r[op & 7] & 15); return; }
	if ((op & 0xf1c0) == 0xe040) { bitop_reg(rd, (op >> 4) & 3, op & 15); return; }
	if ((op & 0xf1c0) == 0xe180) { bitop_mem((uint16_t)cpu.r[rd], (op >> 4) & 3, op & 15); return; }
	if ((op & 0xf1c0) == 0xe1c0) { bitop_mem(cpu.r[rd] | (((SR >> 10) & 0x3f) << 16), (op >> 4) & 3, op & 15); return; }
	if ((op & 0xf1c8) == 0xe100) { bitop_mem((uint16_t)cpu.r[rd], (op >> 4) & 3, cpu.r[op & 7] & 15); return; }
	if ((op & 0xf1c8) == 0xe140) { bitop_mem(cpu.r[rd] | (((SR >> 10) & 0x3f) << 16), (op >> 4) & 3, cpu.r[op & 7] & 15); return; }
	if ((op & 0xf1f8) == 0xe008) {
		uint32_t l = cpu.r[rd] * cpu.r[op & 7];
		cpu.icount -= 12;
		cpu.r[R_R4] = l >> 16; cpu.r[R_R3] = (uint16_t)l;
		return;
	}
	if ((op & 0xf188) == 0xe108) {
		uint32_t rs = op & 7, sh = cpu.r[rs] & 0x1f;
		switch ((op >> 4) & 7) {
		case 0: cpu.r[rd] = (uint16_t)((int32_t)(int16_t)cpu.r[rd] >> sh); return;
		case 1: { uint32_t res = (uint32_t)((int32_t)(cpu.r[rd] << 16) >> sh); cpu.r[R_R3] |= (uint16_t)res; cpu.r[R_R4] = (uint16_t)(res >> 16); return; }
		case 2: cpu.r[rd] = (uint16_t)(cpu.r[rd] << sh); return;
		case 3: { uint32_t res = (uint32_t)(uint16_t)cpu.r[rd] << sh; cpu.r[R_R3] = (uint16_t)res; cpu.r[R_R4] |= (uint16_t)(res >> 16); return; }
		case 4: cpu.r[rd] = (uint16_t)(cpu.r[rd] >> sh); return;
		case 5: { uint32_t res = (cpu.r[rd] << 16) >> sh; cpu.r[R_R3] |= (uint16_t)res; cpu.r[R_R4] = (uint16_t)(res >> 16); return; }
		}
	}
	/* unknown: treat as nop */
}

static void exec_fxxx(uint16_t op)
{
	uint32_t opa = (op >> 9) & 7, opb = op & 7;
	switch ((op >> 6) & 7) {
	case 0:
		if ((op & 0xffc0) == 0xfe00) { SR = (SR & 0x03ff) | ((op & 0x3f) << 10); return; }
		if ((op & 0xf1f8) == 0xf020) { cpu.r[opb] = (SR >> 10) & 0x3f; return; }
		if ((op & 0xf1f8) == 0xf028) { SR = (SR & 0x03ff) | ((cpu.r[opb] & 0x3f) << 10); return; }
		if ((op & 0xf1f8) == 0xf030) { cpu.r[opb] = get_fr(); return; }
		if ((op & 0xf1f8) == 0xf038) { set_fr(cpu.r[opb]); return; }
		{
			/* MUL us */
			cpu.icount -= 12;
			uint32_t l = cpu.r[opa] * cpu.r[opb];
			if (cpu.r[opb] & 0x8000) l -= cpu.r[opa] << 16;
			cpu.r[R_R4] = l >> 16; cpu.r[R_R3] = (uint16_t)l;
		}
		return;
	case 1:
		if ((op & 0xf3c0) == 0xf040) {
			/* CALL */
			cpu.icount -= 9;
			uint16_t t = fetch();
			push(PC, &cpu.r[R_SP]);
			push(SR, &cpu.r[R_SP]);
			PC = t;
			SR = (SR & 0xffc0) | (op & 0x3f);
			return;
		}
		if ((op & 0xf3c0) == 0xf240) {
			uint32_t bitop = (op >> 4) & 3, offset = op & 15, d = (op >> 10) & 1;
			uint16_t imm = fetch();
			uint32_t addr = d ? (imm | (((SR >> 10) & 0x3f) << 16)) : imm;
			bitop_mem(addr, bitop, offset);
			return;
		}
		return;
	case 2:
		if ((op & 0xffc0) == 0xfe80) {
			/* JMPF */
			cpu.icount -= 5;
			PC = RD(LPC());
			SR = (SR & 0xffc0) | (op & 0x3f);
			return;
		}
		return;
	case 3:
		if ((op & 0xffc0) == 0xfec0) {
			cpu.icount -= 5;
			PC = cpu.r[R_R3];
			SR = (SR & 0xffc0) | (cpu.r[R_R4] & 0x3f);
			return;
		}
		return;
	case 4:
		if ((op & 0xf1f8) == 0xf108) {
			cpu.icount -= 12;
			uint32_t l = cpu.r[opa] * cpu.r[opb];
			if (cpu.r[opb] & 0x8000) l -= cpu.r[opa] << 16;
			if (cpu.r[opa] & 0x8000) l -= cpu.r[opb] << 16;
			cpu.r[R_R4] = l >> 16; cpu.r[R_R3] = (uint16_t)l;
		}
		return;
	case 5:
		cpu.icount -= 2;
		switch (op & 0xf1ff) {
		case 0xf140: cpu.enable_irq = 0; cpu.enable_fiq = 0; return;
		case 0xf141: cpu.enable_irq = 1; cpu.enable_fiq = 0; return;
		case 0xf142: cpu.enable_irq = 0; cpu.enable_fiq = 1; return;
		case 0xf143: cpu.enable_irq = 1; cpu.enable_fiq = 1; return;
		case 0xf144: cpu.fir_move = 1; return;
		case 0xf145: cpu.fir_move = 0; return;
		case 0xf146: cpu.fra = 0; return;
		case 0xf147: cpu.fra = 1; return;
		case 0xf148: cpu.enable_irq = 0; return;
		case 0xf149: cpu.enable_irq = 1; return;
		case 0xf14a: if (cpu.bnk) swap_bank(); cpu.bnk = 0; return;
		case 0xf14b: if (!cpu.bnk) swap_bank(); cpu.bnk = 1; return;
		case 0xf14c: cpu.enable_fiq = 0; return;
		case 0xf14d: cpu.ine = 0; return;
		case 0xf14e: cpu.enable_fiq = 1; return;
		case 0xf14f: cpu.ine = 1; return;
		}
		switch (op & 0xf1e7) {
		case 0xf161: {
			uint32_t addr = cpu.r[R_R3] | ((cpu.r[R_R4] & 0x3f) << 16);
			push(PC, &cpu.r[R_SP]);
			push(SR, &cpu.r[R_SP]);
			PC = addr & 0xffff;
			SR = (SR & 0xffc0) | ((addr >> 16) & 0x3f);
			return;
		}
		case 0xf164: {
			uint16_t r4 = cpu.r[R_R4];
			if (r4 & 0x8000) cpu.r[R_R2] = __builtin_clz(~((uint32_t)r4 << 16)) - 1;
			else cpu.r[R_R2] = (r4 ? __builtin_clz((uint32_t)r4 << 16) : 16) - 1;
			return;
		}
		}
		return; /* nop / unimplemented */
	case 6:
		muls_ss(opa, opb, ((op >> 3) & 7) ? ((op >> 3) & 7) : 16);
		return;
	case 7:
		muls_ss(opa, opb, ((op >> 3) & 7) + 8);
		return;
	}
}

static inline int cond_true(uint32_t op0)
{
	uint32_t s = SR;
	switch (op0) {
	case 0: return !(s & F_C);
	case 1: return (s & F_C) != 0;
	case 2: return !(s & F_S);
	case 3: return (s & F_S) != 0;
	case 4: return !(s & F_Z);
	case 5: return (s & F_Z) != 0;
	case 6: return !(s & F_N);
	case 7: return (s & F_N) != 0;
	case 8: return (s & (F_Z | F_C)) != F_C;
	case 9: return (s & (F_Z | F_C)) == F_C;
	case 10: return (s & (F_Z | F_S)) != 0;
	case 11: return !(s & (F_Z | F_S));
	case 12: return ((s >> 9) & 1) == ((s >> 7) & 1);
	case 13: return ((s >> 9) & 1) != ((s >> 7) & 1);
	case 14: return 1;
	}
	return 0;
}

static void exec_remaining(uint16_t op)
{
	uint32_t op0 = (op >> 12) & 15, opa = (op >> 9) & 7, op1 = (op >> 6) & 7, opn = (op >> 3) & 7, opb = op & 7;
	uint32_t r0, r1 = 0, r2 = 0, lres;

	if (op1 == 2) {
		if (op0 == 0x0d) {
			/* push */
			uint32_t n = opn, rr = opa;
			cpu.icount -= 4 + 2 * n;
			while (n--) { push(cpu.r[rr & 7], &cpu.r[opb]); rr--; }
			return;
		}
		if (op0 == 0x09) {
			if (op == 0x9a98) {
				/* reti */
				cpu.icount -= 8;
				if (cpu.ine) set_fr(pop(&cpu.r[R_SP]));
				SR = pop(&cpu.r[R_SP]);
				PC = pop(&cpu.r[R_SP]);
				if (cpu.fiq) cpu.fiq = 0;
				else if (cpu.irq) cpu.irq = 0;
				return;
			}
			uint32_t n = opn, rr = opa;
			cpu.icount -= 4 + 2 * n;
			while (n--) { ++rr; uint16_t v = pop(&cpu.r[opb]); if (rr < 8) cpu.r[rr] = v; }
			return;
		}
	}

	r0 = cpu.r[opa];
	const int store = (op0 == 0x0d);

	switch (op1) {
	case 0: /* [bp+imm6] */
		cpu.icount -= 6;
		r2 = (uint16_t)(cpu.r[R_BP] + (op & 0x3f));
		if (!store) r1 = RD(r2);
		break;
	case 1: /* imm6 */
		cpu.icount -= 2;
		r1 = op & 0x3f;
		break;
	case 3: {
		cpu.icount -= (opa == 7 ? 7 : 6);
		uint32_t ls = opn & 3;
		if (opn & 4) {
			switch (ls) {
			case 0: r2 = LREG(opb); if (!store) r1 = RD(r2); break;
			case 1: r2 = LREG(opb); if (!store) r1 = RD(r2);
				cpu.r[opb] = (uint16_t)(cpu.r[opb] - 1); if (cpu.r[opb] == 0xffff) SR -= 0x0400; break;
			case 2: r2 = LREG(opb); if (!store) r1 = RD(r2);
				cpu.r[opb] = (uint16_t)(cpu.r[opb] + 1); if (cpu.r[opb] == 0) SR += 0x0400; break;
			case 3: cpu.r[opb] = (uint16_t)(cpu.r[opb] + 1); if (cpu.r[opb] == 0) SR += 0x0400;
				r2 = LREG(opb); if (!store) r1 = RD(r2); break;
			}
		} else {
			switch (ls) {
			case 0: r2 = cpu.r[opb]; if (!store) r1 = RD(r2); break;
			case 1: r2 = cpu.r[opb]; if (!store) r1 = RD(r2); cpu.r[opb] = (uint16_t)(cpu.r[opb] - 1); break;
			case 2: r2 = cpu.r[opb]; if (!store) r1 = RD(r2); cpu.r[opb] = (uint16_t)(cpu.r[opb] + 1); break;
			case 3: cpu.r[opb] = (uint16_t)(cpu.r[opb] + 1); r2 = cpu.r[opb]; if (!store) r1 = RD(r2); break;
			}
		}
		break;
	}
	case 4:
		switch (opn) {
		case 0: cpu.icount -= (opa == 7 ? 5 : 3); r1 = cpu.r[opb]; break;
		case 1: cpu.icount -= (opa == 7 ? 5 : 4); r0 = cpu.r[opb]; r1 = fetch(); break;
		case 2: cpu.icount -= (opa == 7 ? 8 : 7); r0 = cpu.r[opb]; r2 = fetch(); if (!store) r1 = RD(r2); break;
		case 3: cpu.icount -= (opa == 7 ? 8 : 7); r1 = r0; r0 = cpu.r[opb]; r2 = fetch(); break;
		default: {
			cpu.icount -= (opa == 7 ? 5 : 3);
			uint32_t shift = (cpu.r[opb] << 4) | cpu.sb;
			if (shift & 0x80000) shift |= 0xf00000;
			shift >>= (opn - 3);
			cpu.sb = shift & 0x0f;
			r1 = (uint16_t)(shift >> 4);
			break;
		}
		}
		break;
	case 5:
		cpu.icount -= (opa == 7 ? 5 : 3);
		if (opn & 4) {
			uint32_t shift = ((cpu.r[opb] << 4) | cpu.sb) >> (opn - 3);
			cpu.sb = shift & 0x0f;
			r1 = (uint16_t)(shift >> 4);
		} else {
			uint32_t shift = ((cpu.sb << 16) | cpu.r[opb]) << (opn + 1);
			cpu.sb = (shift >> 16) & 0x0f;
			r1 = (uint16_t)shift;
		}
		break;
	case 6: {
		cpu.icount -= (opa == 7 ? 5 : 3);
		uint32_t shift = (((cpu.sb << 16) | cpu.r[opb]) << 4) | cpu.sb;
		if (opn & 4) { shift >>= (opn - 3); cpu.sb = shift & 0x0f; }
		else { shift <<= (opn + 1); cpu.sb = (shift >> 20) & 0x0f; }
		r1 = (uint16_t)(shift >> 4);
		break;
	}
	case 7:
		cpu.icount -= (opa == 7 ? 6 : 5);
		r2 = op & 0x3f;
		if (!store) r1 = RD(r2);
		break;
	default:
		return;
	}

	const int uf = (opa != 7);
	switch (op0) {
	case 0x00: lres = r0 + r1; if (uf) nzsc(lres, r0, r1); break;
	case 0x01: lres = r0 + r1 + ((SR & F_C) ? 1 : 0); if (uf) nzsc(lres, r0, r1); break;
	case 0x02: lres = r0 + (uint16_t)(~r1) + 1; if (uf) nzsc(lres, r0, (uint16_t)~r1); break;
	case 0x03: lres = r0 + (uint16_t)(~r1) + ((SR & F_C) ? 1 : 0); if (uf) nzsc(lres, r0, (uint16_t)~r1); break;
	case 0x04: lres = r0 + (uint16_t)(~r1) + 1; if (uf) nzsc(lres, r0, (uint16_t)~r1); return;
	case 0x06: lres = -r1; if (uf) nz(lres); break;
	case 0x08: lres = r0 ^ r1; if (uf) nz(lres); break;
	case 0x09: lres = r1; if (uf) nz(lres); break;
	case 0x0a: lres = r0 | r1; if (uf) nz(lres); break;
	case 0x0b: lres = r0 & r1; if (uf) nz(lres); break;
	case 0x0c: lres = r0 & r1; if (uf) nz(lres); return;
	case 0x0d: WR(r2, r0); return;
	default: return;
	}

	if (op1 == 4 && opn == 3) WR(r2, lres);
	else cpu.r[opa] = (uint16_t)lres;
}

/* ---- idle loop detection: short backward loops that only load/compare ---- */
static uint32_t idle_cache_pc[16], idle_cache_res[16];
uint32_t unsp_idle_skips;

static int analyze_idle(uint32_t target, uint32_t br)
{
	uint32_t a = target;
	int n = 0;
	while (a < br) {
		uint16_t op = RD(a++);
		uint32_t op0 = op >> 12, op1 = (op >> 6) & 7, opn = (op >> 3) & 7;
		if (++n > 6) return 0;
		if (op0 != 9 && op0 != 4 && op0 != 0xc) return 0;
		switch (op1) {
		case 0: case 1: case 7: break;
		case 3: if (opn & 3) return 0; break;
		case 4: if (opn == 1 || opn == 2) a++; else if (opn != 0) return 0; break;
		default: return 0;
		}
		if (op0 == 9 && ((op >> 9) & 7) == 7) return 0; /* load into PC */
	}
	return a == br;
}

static int is_idle_loop(uint32_t br_lpc, uint32_t target)
{
	uint32_t h = (br_lpc ^ (br_lpc >> 4)) & 15;
	if (idle_cache_pc[h] == br_lpc + 1) return idle_cache_res[h];
	int r = analyze_idle(target, br_lpc);
	idle_cache_pc[h] = br_lpc + 1;
	idle_cache_res[h] = r;
	return r;
}

void unsp_flush_idle_cache(void) { for (int i = 0; i < 16; i++) idle_cache_pc[i] = 0; }

#ifdef SPG_TRACE
#include <stdio.h>
extern FILE *trace_fp;
#endif

/* execute exactly one instruction (no irq check); returns 1 if it was reti */
int unsp_step(void)
{
#ifdef SPG_TRACE
	if (trace_fp) fprintf(trace_fp, "%06X %04X  sp=%04X r1=%04X r2=%04X r3=%04X r4=%04X bp=%04X sr=%04X\n",
		LPC(), RD(LPC()), cpu.r[0], cpu.r[1], cpu.r[2], cpu.r[3], cpu.r[4], cpu.r[5], SR);
#endif
	uint16_t op = RD(LPC());
#ifdef SPG_PROF_DS
	{ extern uint32_t prof_ops; prof_ops++; }
#endif
#ifdef SPG_COUNT
	{ extern unsigned long long op_count; extern unsigned pc_hist[]; op_count++; pc_hist[LPC() & 0x3fffff]++; }
#endif
	add_lpc(1);
	uint32_t op0 = op >> 12;
	if (op0 == 0xf) {
		exec_fxxx(op);
	} else if (((op >> 9) & 7) == 7 && ((op >> 6) & 7) < 2) {
		if (cond_true(op0)) {
			cpu.icount -= 4;
			int32_t imm = op & 0x3f;
			if (((op >> 6) & 7) == 0) add_lpc(imm);
			else {
				uint32_t br = LPC() - 1;
				add_lpc(-imm);
				if (imm <= 8 && is_idle_loop(br, LPC())) {
					unsp_idle_skips++;
					if (cpu.icount > 0) cpu.icount = 0;
				}
			}
		} else {
			cpu.icount -= 2;
		}
	} else if (op0 == 0xe) {
		exec_exxx(op);
	} else {
		exec_remaining(op);
		if (op == 0x9a98) return 1;
	}
	return 0;
}

ITCM_FN void unsp_check_irqs(void) { if (cpu.sirq) check_irqs(); }
int unsp_is_idle_loop(uint32_t br_lpc, uint32_t target) { return is_idle_loop(br_lpc, target); }

#ifndef USE_JIT
ITCM_CODE void unsp_run(void)
{
	while (cpu.icount > 0) {
		if (!unsp_step() && cpu.sirq) check_irqs();
	}
}
#endif
