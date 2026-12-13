// license:GPL-2.0+
// copyright-holders:Team Europe
/* Unicorn-based test backend: runs the ARM code produced by the JIT on the PC */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <unicorn/unicorn.h>
#include "../core/spg.h"
#include "../core/jit.h"

#define CODE_ADDR  0x02100000
#define CODE_SIZE  (512 * 1024)
#define HELP_ADDR  0x02000000
#define RET_ADDR   0x02000100
#define CPU_ADDR   0x0B000000
#define SPG_ADDR   0x00000000   /* guest RAM at address 0: word a at 2*a (as on the DS) */
#define STACK_ADDR 0x0B100000

static uc_engine *uc;
static uint32_t codebuf[CODE_SIZE / 4] __attribute__((aligned(4096)));

static void hook_help(uc_engine *u, uint64_t addr, uint32_t size, void *ud)
{
	uint32_t r0, r1, r10, r11;
	uc_reg_read(u, UC_ARM_REG_R0, &r0);
	uc_reg_read(u, UC_ARM_REG_R1, &r1);
	uc_reg_read(u, UC_ARM_REG_R10, &r10);
	uc_reg_read(u, UC_ARM_REG_R11, &r11);
	cpu.r[R_SR] = r10;
	cpu.icount = (int32_t)r11;            /* r11 = live icount in generated code */
	uint32_t r3v = 0; int set3 = 0;
	if (addr == HELP_ADDR) {
		r0 = spg_mem_read(r0 & 0x3fffff);
		uc_reg_write(u, UC_ARM_REG_R0, &r0);
	} else if (addr == HELP_ADDR + 12) {
		r3v = spg_mem_read(r0 & 0x3fffff); set3 = 1;
	} else if (addr == HELP_ADDR + 8) {
		r0 = jit_link_c(r0, r1);
		uc_reg_write(u, UC_ARM_REG_R0, &r0);
		r10 = cpu.r[R_SR];
		uc_reg_write(u, UC_ARM_REG_R10, &r10);
		return;
	} else if (addr == HELP_ADDR + 4) {
		uint32_t a = r0 & 0x3fffff;
		if (a < 0x2800) { spgm.ram[a] = r1; }
		else spg_write(a, r1);
	}
	r10 = cpu.r[R_SR];
	uc_reg_write(u, UC_ARM_REG_R10, &r10);
	r11 = (uint32_t)cpu.icount;
	uc_reg_write(u, UC_ARM_REG_R11, &r11);
	/* clobber scratch like real code would */
	uint32_t junk = 0xdeadbeef;
	uc_reg_write(u, UC_ARM_REG_R2, &junk); uc_reg_write(u, UC_ARM_REG_R3, &junk); uc_reg_write(u, UC_ARM_REG_R12, &junk);
	if (addr != HELP_ADDR) uc_reg_write(u, UC_ARM_REG_R0, &junk);
	uc_reg_write(u, UC_ARM_REG_R1, &junk);
	if (set3) uc_reg_write(u, UC_ARM_REG_R3, &r3v);
}

static void sync_code(void *p, uint32_t len) { (void)p; (void)len; uc_ctl_remove_cache(uc, CODE_ADDR, CODE_ADDR + CODE_SIZE); }

static void run_block_raw(uint32_t code);
static spg_t snap_spg, jit_spg; static spgmem_t snap_m, jit_m; static unsp_t snap_cpu, jit_cpu;
static long nblk;
uint8_t jit_blk_nops[CODE_SIZE / 4];
static void run_block(uint32_t code)
{
	if (!getenv("LOCKSTEP")) { run_block_raw(code); return; }
	nblk++;
	snap_spg = spg; snap_m = spgm; snap_cpu = cpu;
	uint32_t lpc0 = ((cpu.r[R_SR] & 0x3f) << 16) | cpu.r[R_PC];
	run_block_raw(code);
	jit_spg = spg; jit_m = spgm; jit_cpu = cpu;
	uint32_t lpc1 = ((cpu.r[R_SR] & 0x3f) << 16) | cpu.r[R_PC];
	spg = snap_spg; spgm = snap_m; cpu = snap_cpu;
	int steps = 0;
	int nops = jit_blk_nops[(code - CODE_ADDR) >> 2];
	do { unsp_step(); steps++; } while (steps < nops && (((cpu.r[R_SR] & 0x3f) << 16) | cpu.r[R_PC]) != lpc1);
	int bad = 0;
	for (int i = 0; i < 8; i++) if ((cpu.r[i] & 0xffff) != (jit_cpu.r[i] & 0xffff)) bad = 1;
	if (cpu.icount != jit_cpu.icount && jit_cpu.icount > 0) bad |= 2;
	if (memcmp(spgm.ram, jit_m.ram, sizeof(spgm.ram))) bad |= 4;
	if (cpu.sb != jit_cpu.sb) bad |= 8;
	if (bad) {
		fprintf(stderr, "LOCKSTEP mismatch (%d) block %06X -> %06X after %d interp steps (blk #%ld)\n", bad, lpc0, lpc1, steps, nblk);
		const char *nm[8] = {"sp","r1","r2","r3","r4","bp","sr","pc"};
		for (int i = 0; i < 8; i++) fprintf(stderr, "  %s start %04X interp %04X jit %04X\n", nm[i], snap_cpu.r[i]&0xffff, cpu.r[i]&0xffff, jit_cpu.r[i]&0xffff);
		fprintf(stderr, "  icount start %d interp %d jit %d\n", snap_cpu.icount, cpu.icount, jit_cpu.icount);
		for (int i = 0; i < 0x2800; i++) if (spgm.ram[i] != jit_m.ram[i]) { fprintf(stderr, "  ram[%04X] interp %04X jit %04X\n", i, spgm.ram[i], jit_m.ram[i]); break; }
		for (uint32_t a = lpc0; a < lpc0 + steps + 3; a++) fprintf(stderr, "  %06X: %04X\n", a, spg_mem_read(a));
		uint32_t *p = (uint32_t *)((uint8_t *)codebuf + (code - CODE_ADDR));
		FILE *f = fopen("/tmp/claude-0/blk.bin", "wb"); fwrite(p, 4, 256, f); fclose(f);
		fprintf(stderr, "  code at %08X dumped\n", code);
		exit(1);
	}
	/* continue with the interpreter's state (identical) but keep jit icount semantics */
	cpu.icount = jit_cpu.icount;
}
static void run_block_raw(uint32_t code)
{
	uint32_t r0 = CPU_ADDR, sp = STACK_ADDR + 0x10000, lr = RET_ADDR;
	uc_reg_write(uc, UC_ARM_REG_R0, &r0);
	uc_reg_write(uc, UC_ARM_REG_SP, &sp);
	uc_reg_write(uc, UC_ARM_REG_LR, &lr);
	uc_err e = uc_emu_start(uc, code, RET_ADDR, 0, 100000);
	if (e) { fprintf(stderr, "uc error %s at block %08x\n", uc_strerror(e), code); exit(1); }
}

static void hook_dyn(uc_engine *u, uint64_t addr, uint32_t size, void *ud);
/* ICSIM: 8KB 4-way 32-byte-line instruction cache model over the generated code */
static uint32_t ic_tag[64][4]; static unsigned long ic_ins, ic_miss, ic_acc; static uint32_t ic_rng = 1;
static unsigned *ic_cnt;
static void hook_icsim(uc_engine *u, uint64_t addr, uint32_t size, void *ud)
{
	(void)u; (void)ud;
	ic_ins += size / 4;
	if (ic_cnt) for (uint32_t a = addr; a < addr + size; a += 4) ic_cnt[(a - CODE_ADDR) >> 2]++;
	for (uint32_t l = (uint32_t)addr >> 5; l <= ((uint32_t)addr + size - 1) >> 5; l++) {
		uint32_t set = l & 63, *t = ic_tag[set];
		ic_acc++;
		if (t[0] == l + 1 || t[1] == l + 1 || t[2] == l + 1 || t[3] == l + 1) continue;
		ic_miss++;
		ic_rng = ic_rng * 1103515245 + 12345;
		t[(ic_rng >> 16) & 3] = l + 1;
	}
}
void jit_icsim_report(int frames)
{
	if (!getenv("ICSIM")) return;
	fprintf(stderr, "icsim: frames %d  ins/frame %lu  lines/frame %lu  misses/frame %lu  est cycles/frame %lu (ins + 40*miss)\n",
		frames, ic_ins / frames, ic_acc / frames, ic_miss / frames, (ic_ins + 40 * ic_miss) / frames);
	if (ic_cnt) { FILE *f = fopen(getenv("ICDUMP"), "wb"); fwrite(codebuf, 1, CODE_SIZE, f); fwrite(ic_cnt, 4, CODE_SIZE / 4, f); fclose(f); }
}
void jit_icsim_reset(void) { ic_ins = ic_miss = ic_acc = 0; if (ic_cnt) memset(ic_cnt, 0, CODE_SIZE); }
void jit_backend_init(void)
{
	if (uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc)) { fprintf(stderr, "uc_open failed\n"); exit(1); }
	uint32_t model = UC_CPU_ARM_946;
	uc_ctl_set_cpu_model(uc, model);
	uc_mem_map_ptr(uc, CODE_ADDR, CODE_SIZE, UC_PROT_ALL, codebuf);
	static uint32_t helpers[1024] __attribute__((aligned(4096)));
	for (int i = 0; i < 1024; i++) helpers[i] = 0xE12FFF1E; /* bx lr */
	uc_mem_map_ptr(uc, HELP_ADDR, 4096, UC_PROT_ALL, helpers);
	uc_mem_map_ptr(uc, CPU_ADDR, 4096, UC_PROT_ALL, &cpu);
	size_t spgsz = (sizeof(spgm) + 4095) & ~4095;
	uc_mem_map_ptr(uc, SPG_ADDR, spgsz, UC_PROT_ALL, &spgm);
	uc_mem_map(uc, STACK_ADDR, 0x10000, UC_PROT_ALL);
	uc_hook h;
	uc_hook_add(uc, &h, UC_HOOK_CODE, hook_help, NULL, HELP_ADDR, HELP_ADDR + 16);
	uc_mem_map_ptr(uc, 0x04000000, (jit_htab_size() + 4095) & ~4095, UC_PROT_ALL, jit_htab_host());
	jit_cfg.code_host = codebuf;
	jit_cfg.code_target = CODE_ADDR;
	jit_cfg.code_size = CODE_SIZE;
	jit_cfg.h_read = HELP_ADDR;
	jit_cfg.h_write = HELP_ADDR + 4;
	jit_cfg.h_link = HELP_ADDR + 8;
	jit_cfg.h_read3 = HELP_ADDR + 12;
	jit_cfg.htab_target = 0x04000000;
	jit_cfg.chain = (getenv("LOCKSTEP") || getenv("NOCHAIN")) ? 0 : 1;
	jit_cfg.sync_code = sync_code;
	jit_cfg.run_block = run_block;
	cpu.ram_base = SPG_ADDR + offsetof(spgmem_t, ram);
	jit_init();
	if (getenv("ICSIM")) { static uc_hook h3; if (getenv("ICDUMP")) ic_cnt = calloc(CODE_SIZE / 4, 4); uc_hook_add(uc, &h3, UC_HOOK_BLOCK, hook_icsim, NULL, CODE_ADDR, CODE_ADDR + CODE_SIZE - 1); }
	if (getenv("DYNHIST")) { extern uint32_t jit_dyn_addr(void); static uc_hook h2; uc_hook_add(uc, &h2, UC_HOOK_CODE, hook_dyn, NULL, jit_dyn_addr(), jit_dyn_addr()); }
}

static unsigned ihist[0x400000];
static unsigned dynhist[0x400000];
static void hook_dyn(uc_engine *u, uint64_t addr, uint32_t size, void *ud)
{
	uint32_t r0, r10; uc_reg_read(u, UC_ARM_REG_R0, &r0); uc_reg_read(u, UC_ARM_REG_R10, &r10);
	dynhist[((r10 & 0x3f) << 16) | (r0 & 0xffff)]++;
}
void jit_dyn_report(void)
{
	static int idx[64]; unsigned long tot = 0;
	for (int i = 0; i < 0x400000; i++) tot += dynhist[i];
	fprintf(stderr, "dynamic exits total %lu\n", tot);
	for (int k = 0; k < 25; k++) {
		int best = -1; unsigned bv = 0;
		for (int i = 0; i < 0x400000; i++) if (dynhist[i] > bv) { int dup = 0; for (int j = 0; j < k; j++) if (idx[j] == i) dup = 1; if (!dup) { bv = dynhist[i]; best = i; } }
		if (best < 0) break; idx[k] = best;
		fprintf(stderr, "  %06X %8u  prev2 %04X prev1 %04X\n", best, bv, spg_mem_read(best - 2), spg_mem_read(best - 1));
	}
}
static unsigned char seen[0x400000]; static unsigned nseen;
void jit_note_compile(uint32_t lpc) { if (!seen[lpc & 0x3fffff]++) nseen++; }
void jit_interp_hist(uint32_t lpc) { ihist[lpc & 0x3fffff]++; }
void jit_report(void)
{
	if (getenv("DYNHIST")) jit_dyn_report();
	fprintf(stderr, "jit: blocks %u ops %u code %u flushes %u errors %u idle %u interp %u runs %u links %u\n",
		jit_stats.blocks, jit_stats.guest_ops, jit_stats.code_bytes, jit_stats.flushes, jit_stats.errors,
		jit_stats.idle_loops, jit_stats.interp_ops, jit_stats.block_runs, jit_stats.links);
	fprintf(stderr, "distinct block entries %u\n", nseen);
	/* top interpreted pcs */
	for (int k = 0; k < 15; k++) {
		unsigned best = 0, bi = 0;
		for (unsigned i = 0; i < 0x400000; i++) if (ihist[i] > best) { best = ihist[i]; bi = i; }
		if (!best) break;
		fprintf(stderr, "  interp %06X x%u op %04X\n", bi, best, spg_mem_read(bi));
		ihist[bi] = 0;
	}
}
