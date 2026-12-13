// license:GPL-2.0+
// copyright-holders:Ryan Holtz, David Haywood, Team Europe
// contains code derived from MAME's SPG2xx and JAKKS drivers (BSD-3-Clause, see LICENSE-MAME-BSD.txt)
/*
 * SPG24x SoC: memory map, IO, timers, IRQ routing, video registers, DMA,
 * I2C EEPROM (24C04 bit-banged on port C) - Jakks Pacific configuration.
 * Port of MAME spg2xx_io / spg2xx_video / spg2xx_sysdma / i2cmem (BSD-3-Clause).
 */
#include <string.h>
#include "spg.h"

#ifdef JIT_UC
spgmem_t spgm __attribute__((aligned(4096)));
spg_t spg;
spgvram_t spgv;
#elif defined(SPG_3DS_FIXED)
spgvram_t spgv;                /* spgm: fixed address, see spg.h */
spg_t spg;
#else
ITCM_RAM spgmem_t spgm;   /* guest RAM at the start of ITCM: 1-cycle access, and the JIT addresses word a as [2*a] */
spgvram_t spgv;
DTCM_BSS spg_t spg;
#endif
void (*spg_hook_line)(int line);
void (*spg_hook_vblank)(void);
void (*spg_hook_batch)(void);

#define VIRQ_EN   spg.vregs[0x62]
#define VIRQ_ST   spg.vregs[0x63]
#define IRQ_EN    spg.io[0x21]
#define IRQ_ST    spg.io[0x22]

enum {
	REG_IO_MODE = 0x00, REG_IOA_DATA, REG_IOA_BUFFER, REG_IOA_DIR, REG_IOA_ATTRIB, REG_IOA_MASK,
	REG_IOB_DATA, REG_IOB_BUFFER, REG_IOB_DIR, REG_IOB_ATTRIB, REG_IOB_MASK,
	REG_IOC_DATA, REG_IOC_BUFFER, REG_IOC_DIR, REG_IOC_ATTRIB, REG_IOC_MASK,
	REG_TIMEBASE_SETUP = 0x10, REG_TIMEBASE_CLEAR, REG_TIMERA_DATA, REG_TIMERA_CTRL, REG_TIMERA_ON,
	REG_TIMERA_IRQCLR, REG_TIMERB_DATA, REG_TIMERB_CTRL, REG_TIMERB_ON, REG_TIMERB_IRQCLR,
	REG_VERT_LINE = 0x1c,
	REG_SYSTEM_CTRL = 0x20, REG_INT_CTRL, REG_INT_CLEAR, REG_EXT_MEMORY_CTRL, REG_WATCHDOG_CLEAR,
	REG_ADC_CTRL, REG_ADC_PAD, REG_ADC_DATA, REG_SLEEP_MODE, REG_WAKEUP_SOURCE, REG_WAKEUP_TIME,
	REG_NTSC_PAL = 0x2b, REG_PRNG1 = 0x2c, REG_PRNG2, REG_FIQ_SEL, REG_DATA_SEGMENT,
	REG_I2C_CMD = 0x58, REG_I2C_STATUS, REG_I2C_ACCESS, REG_I2C_ADDR, REG_I2C_SUBADDR,
	REG_I2C_DATA_OUT, REG_I2C_DATA_IN, REG_I2C_MODE,
};

/* ------------------------------------------------------------------ irq */

ITCM_FN static void update_cpu_irqs(void)
{
	uint32_t act = IRQ_EN & IRQ_ST;
	uint32_t m = 0;
	if (act & 0x0c00) m |= 1u << 3;            /* IRQ2 timers */
	if (act & 0x6100) m |= 1u << 4;            /* IRQ3 uart/adc/spi */
	/* SPI receive: the Rx interrupt enable in the SPI unit is enough (TV Touch Spider-Man never sets 0x4000
	   in the interrupt control register, Star Wars does) */
	if ((IRQ_ST & 0x4000) && (spg.io[0x43] & 0x4000)) m |= 1u << 4;
	if (act & 0x1200) m |= 1u << 6;            /* IRQ5 external */
	if (act & 0x0070) m |= 1u << 7;            /* IRQ6 1k/2k/4k */
	if (act & 0x008b) m |= 1u << 8;            /* IRQ7 tmb/4hz/key */
	uint32_t v = (VIRQ_ST & VIRQ_EN) != 0;
	uint32_t a = spg.irq_src_audio_ch != 0;
	if (spg.fiq_vector == 0) m |= (v | a);
	else m |= (v << 1) | a;
	if ((spg.beat_count & 0xc000) == 0xc000) m |= 1u << 5; /* IRQ4 beat */
	uint32_t nb = m & ~cpu.sirq;
	cpu.sirq = m;
#ifdef USE_JIT
	/* make the running JIT code leave at its next block exit (the dispatcher checks IRQs) */
	if (nb && cpu.icount > 0) { cpu.irq_steal += cpu.icount; cpu.icount = 0; }
#else
	(void)nb;
#endif
}

/* --------------------------------------------------------------- eeprom */

enum { ST_IDLE, ST_DEVSEL, ST_ADDRLOW, ST_DATAIN, ST_READSELACK, ST_DATAOUT, ST_RESET };

static void eep_write_sda(int st)
{
	st &= 1;
	if (spg.eep.sdaw == st) return;
	spg.eep.sdaw = st;
	if (spg.eep.scl && spg.eep.sdar) {
		if (st) {
			if (spg.eep.page_written > 0) {
				int base = spg.eep.byteaddr & spg.eep_mask;
				int root = base & ~15;
				for (int i = 0; i < spg.eep.page_written; i++)
					spgv.eep_data[root | ((base + i) & 15)] = spg.eep.page[i];
				spg.eep.page_written = 0;
				spg.eep.dirty = 1;
			}
			spg.eep.state = ST_IDLE;
		} else {
			spg.eep.state = ST_DEVSEL;
			spg.eep.bits = 0;
		}
	}
}

static void eep_write_scl(int st)
{
	st &= 1;
	if (spg.eep.scl == st) return;
	spg.eep.scl = st;
	switch (spg.eep.state) {
	case ST_DEVSEL: case ST_ADDRLOW: case ST_DATAIN:
		if (spg.eep.bits < 8) {
			if (st) { spg.eep.shift = ((spg.eep.shift << 1) | spg.eep.sdaw) & 0xff; spg.eep.bits++; }
		} else {
			if (st) spg.eep.bits++;
			else {
				if (spg.eep.bits == 8) {
					switch (spg.eep.state) {
					case ST_DEVSEL:
						spg.eep.devsel = spg.eep.shift;
						if (spg.eep.devsel == 0) spg.eep.state = ST_RESET;
						else if ((spg.eep.devsel & (0xfe & ~(spg.eep_mask >> 7))) != (0xa0 & ~(spg.eep_mask >> 7))) spg.eep.state = ST_IDLE;
						else if ((spg.eep.devsel & 1) == 0) spg.eep.state = ST_ADDRLOW;
						else spg.eep.state = ST_READSELACK;
						break;
					case ST_ADDRLOW:
						spg.eep.byteaddr = spg.eep.shift | (((spg.eep.devsel & 0xfe) << 7) & spg.eep_mask);
						spg.eep.page_offset = 0;
						spg.eep.page_written = 0;
						spg.eep.state = ST_DATAIN;
						break;
					case ST_DATAIN:
						spg.eep.page[spg.eep.page_offset] = spg.eep.shift;
						spg.eep.page_offset = (spg.eep.page_offset + 1) & 15;
						if (++spg.eep.page_written > 16) spg.eep.page_written = 16;
						break;
					}
					if (spg.eep.state != ST_IDLE) spg.eep.sdar = 0;
				} else {
					spg.eep.bits = 0;
					spg.eep.sdar = 1;
				}
			}
		}
		break;
	case ST_READSELACK:
		spg.eep.bits = 0;
		spg.eep.state = ST_DATAOUT;
		break;
	case ST_DATAOUT:
		if (spg.eep.bits < 8) {
			if (st) spg.eep.bits++;
			else {
				if (spg.eep.bits == 0) {
					spg.eep.shift = spgv.eep_data[spg.eep.byteaddr & spg.eep_mask];
					spg.eep.byteaddr = (spg.eep.byteaddr + 1) & spg.eep_mask;
				}
				spg.eep.sdar = (spg.eep.shift >> 7) & 1;
				spg.eep.shift = (spg.eep.shift << 1) & 0xff;
			}
		} else {
			if (st) {
				if (spg.eep.sdaw) spg.eep.state = ST_IDLE;
				spg.eep.bits = 0;
			} else spg.eep.sdar = 1;
		}
		break;
	case ST_RESET:
		if (st) {
			if (spg.eep.bits > 8) { spg.eep.state = ST_IDLE; spg.eep.sdar = 1; }
			spg.eep.bits++;
		}
		break;
	}
}

static int eep_read_sda(void)
{
	if (spg.eep.state == ST_IDLE) return spg.eep.sdaw & 1;
	return spg.eep.sdar & 1;
}

/* ----------------------------------------------------------------- gpio */

ITCM_FN static void do_gpio(uint32_t offset, int write)
{
	uint32_t index = (offset - 1) / 5;
	uint16_t buffer = spg.io[5 * index + 2];
	uint16_t dir = spg.io[5 * index + 3];
	uint16_t attr = spg.io[5 * index + 4];
	uint16_t special = spg.io[5 * index + 5];
	uint16_t push = dir, pull = ~dir;
	uint16_t what = buffer & (push | pull);
	what ^= (dir & ~attr);
	what &= ~special;
	uint16_t omask = push & ~special;
	switch (index) {
	case 0:
		if (write && spg.game && spg.game->gkr) spg.key_mode = (what == 0xffff);
		what &= ~pull;
		if (!write) {
			uint16_t in = (spg.game && spg.game->in_portc) ? 0 : spg.input;
			if (spg.key_mode) in = (in & 0xfff0) | 0x000f;
			what |= in & pull & ~special;
		}
		break;
	case 1:
		what &= ~pull;
		if (!write && spg.game) what |= spg.game->portb & pull & ~special;
		break;
	case 2:
		if (write && spg.eep_mask) {
			if (omask & 2) eep_write_scl((what >> 1) & 1);
			if (omask & 1) eep_write_sda(what & 1);
		}
		what &= ~pull;
		if (!write) {
			uint16_t in = spg.game ? spg.game->p3 : 0x0008;
			if (spg.game && spg.game->in_portc) in |= spg.input;
			if (spg.eep_mask) in = (in & ~1) | (eep_read_sda() ? 1 : 0);
			what |= in & pull & ~special;
		}
		break;
	}
	if (index == 0 && (special & 0xe000)) {
		uint32_t lpc = ((cpu.r[R_SR] & 0x3f) << 16) | cpu.r[R_PC];
		uint8_t csel = (1 << ((lpc >> 20) & 3)) & 0x0e;
		what |= (csel << 12) & special;
	}
	spg.io[5 * index + 1] = what;
}

/* ---------------------------------------------------------------- timers */

static void timer_ab_rate(uint16_t data)
{
	uint32_t rate = 0;
	switch (data & 7) {
	case 2: rate = 32768; break;
	case 3: rate = 8192; break;
	case 4: rate = 4096; break;
	}
	spg.ab_period = rate;
	switch ((data >> 3) & 7) {
	case 0: spg.timer_b_tick_rate = rate / 2048; break;
	case 1: spg.timer_b_tick_rate = rate / 1024; break;
	case 2: spg.timer_b_tick_rate = rate / 256; break;
	case 4: spg.timer_b_tick_rate = rate / 4; break;
	case 5: spg.timer_b_tick_rate = rate / 2; break;
	case 6: spg.timer_b_tick_rate = 1; break;
	default: spg.timer_b_tick_rate = 0; break;
	}
}

static void timer_c_rate(void)
{
	switch (spg.io[REG_TIMERB_CTRL] & 7) {
	case 2: spg.c_period = 32768; break;
	case 3: spg.c_period = 8192; break;
	case 4: spg.c_period = 4096; break;
	default: spg.c_period = 0; break;
	}
}

ITCM_FN static uint16_t clock_rng(int which)
{
	uint16_t v = spg.io[REG_PRNG1 + which];
	spg.io[REG_PRNG1 + which] = ((v << 1) | (((v >> 14) ^ (v >> 13)) & 1)) & 0x7fff;
	return v;
}

#define HZ_ACC(acc, freq, cycles, body) do { \
	if (freq) { (acc) += (cycles) * (freq); \
		while ((acc) >= SPG_CPU_HZ) { (acc) -= SPG_CPU_HZ; body; } } } while (0)

ITCM_FN static void run_timers(uint32_t cycles)
{
	/* 4096Hz system timer */
	HZ_ACC(spg.sys4k_acc, 4096, cycles, {
		IRQ_ST |= 0x0040;
		if (++spg.div2k == 2) {
			spg.div2k = 0;
			IRQ_ST |= 0x0020;
			if (++spg.div1k == 2) {
				spg.div1k = 0;
				IRQ_ST |= 0x0010;
				if (++spg.div4hz == 256) { spg.div4hz = 0; IRQ_ST |= 0x0008; }
			}
		}
	});
	HZ_ACC(spg.tmb_acc[0], spg.tmb_period[0], cycles, { IRQ_ST |= 0x0001; });
	HZ_ACC(spg.tmb_acc[1], spg.tmb_period[1], cycles, { IRQ_ST |= 0x0002; });
	HZ_ACC(spg.ab_acc, spg.ab_period, cycles, {
		if (spg.timer_b_tick_rate) {
			if (++spg.timer_b_divisor >= spg.timer_b_tick_rate) {
				spg.timer_b_divisor = 0;
				if (++spg.io[REG_TIMERA_DATA] == 0) {
					spg.io[REG_TIMERA_DATA] = spg.timer_a_preload;
					IRQ_ST |= 0x0800;
				}
			}
		}
	});
	HZ_ACC(spg.c_acc, spg.c_period, cycles, {
		if (++spg.io[REG_TIMERB_DATA] == 0) {
			spg.io[REG_TIMERB_DATA] = spg.timer_b_preload;
			IRQ_ST |= 0x0400;
		}
	});
	HZ_ACC(spg.rng_acc, 1234, cycles, { clock_rng(0); clock_rng(1); });
}

/* audio beat timer: 281250/4 Hz */
ITCM_FN static void run_beat(uint32_t cycles)
{
	spg.beat_acc += cycles * 281250u;
	while (spg.beat_acc >= 4u * SPG_CPU_HZ) {
		spg.beat_acc -= 4u * SPG_CPU_HZ;
		if (spg.beat_base_cur > 0) spg.beat_base_cur--;
		if (spg.beat_base_cur == 0) {
			spg.beat_base_cur = spg.beat_base;
			uint16_t bc = spg.beat_count & 0x3fff;
			if (bc > 0) {
				bc--;
				spg.beat_count = (spg.beat_count & ~0x3fff) | bc;
			}
			if (bc == 0 && (spg.beat_count & 0x8000))
				spg.beat_count |= 0x4000;
		}
	}
}

/* ------------------------------------------------------------------- io */

/* ---------------------------------------------------------------- SPI
 * Only what the TV Touch games use: master transfers byte by byte, every byte sent clocks one byte in from
 * the touchpad controller. On command F3 the pad answers with 40 C0 and 21 little-endian words: the 12 X
 * and 8 Y electrode levels (in the order the game copies them) and the end mark C0C0. The game finds the
 * strongest electrode on each axis and interpolates between neighbours (0x1b7d6 in the Star Wars ROM). */
enum { REG_SPI_CTRL = 0x40, REG_SPI_TXSTATUS, REG_SPI_TXDATA, REG_SPI_RXSTATUS, REG_SPI_RXDATA, REG_SPI_MISC };
static const uint8_t tvt_xw[12] = { 4, 5, 6, 7, 16, 17, 18, 19, 15, 14, 13, 12 };   /* packet word of X electrode i */
static const uint8_t tvt_yw[8]  = { 8, 9, 10, 11, 0, 1, 2, 3 };
static __attribute__((noinline)) uint16_t tvt_level(int pos, int centre, int pitch)
{
	if (!spg.tvt_touch) return 2;
	int d = pos - centre; if (d < 0) d = -d;
	int w = pitch * 3 / 2;                     /* a finger covers about three electrodes */
	return d >= w ? 2 : (uint16_t)(2 + 160 * (w - d) / w);
}
static __attribute__((noinline)) void tvt_packet(void)
{
	uint16_t w[21];
	if (spg.tvt_touch == 2) {
		/* two fingers in both top corners (the games' pause / back gesture) */
		for (int i = 0; i < 12; i++) w[tvt_xw[i]] = (i < 2 || i > 9) ? 120 : 2;
		for (int i = 0; i < 8; i++) w[tvt_yw[i]] = i < 2 ? 120 : 2;
	} else {
		for (int i = 0; i < 12; i++) w[tvt_xw[i]] = tvt_level(spg.tvt_x, i * 0x155 + 0xaa, 0x155);
		for (int i = 0; i < 8; i++) w[tvt_yw[i]] = tvt_level(spg.tvt_y, i * 0x200 + 0x100, 0x200);
	}
	w[20] = 0xc0c0;
	uint8_t *q = spgv.tvt_q;
	q[0] = 0x40; q[1] = 0xc0;
	for (int i = 0; i < 21; i++) { q[2 + 2 * i] = w[i] & 0xff; q[3 + 2 * i] = w[i] >> 8; }
	spg.tvt_qn = 44; spg.tvt_qi = 0;
}
static __attribute__((noinline)) void spi_update(void)
{
	uint16_t *st = &spg.io[REG_SPI_RXSTATUS];
	*st = (*st & ~0x000f) | spg.spi_rxn;
	if (spg.spi_rxn) spg.io[REG_SPI_MISC] |= 0x0004; else spg.io[REG_SPI_MISC] &= ~0x0004;
	spg.io[REG_SPI_MISC] |= 0x0003;            /* Tx FIFO empty, not full */
	spg.io[REG_SPI_RXDATA] = spgv.spi_rx[spg.spi_rxs & 15];
	if ((*st & 0xc000) == 0xc000) IRQ_ST |= 0x4000; else IRQ_ST &= ~0x4000;
}
static void update_cpu_irqs(void);
static __attribute__((noinline)) uint16_t spi_rx_read(void)
{
	uint16_t v = spgv.spi_rx[spg.spi_rxs & 15];
	if (spg.spi_rxn) { spg.spi_rxs++; spg.spi_rxn--; spi_update(); update_cpu_irqs(); }
	return v;
}
static __attribute__((noinline)) void spi_ctrl_w(uint16_t data)
{
	spg.io[REG_SPI_CTRL] = data;
	if (!(data & 0x8000)) { spg.tvt_qn = spg.tvt_qi = 0; spg.spi_rxn = 0; spi_update(); }
}
static __attribute__((noinline)) void spi_status_w(uint32_t off, uint16_t data)
{
	spg.io[off] = (spg.io[off] & ~0x40f0) | (data & 0x40f0);
	if (data & 0x8000) spg.io[off] &= ~0x8000;
	if (off == REG_SPI_RXSTATUS) spi_update();
}
static __attribute__((noinline)) void spi_tx(uint8_t b)
{
	uint8_t in = 0x00;
	if (spg.game && spg.game->in_portc) {
		if (spg.tvt_qi < spg.tvt_qn) in = spgv.tvt_q[spg.tvt_qi++];
		else if (b == 0xf3) tvt_packet();
	}
	if (spg.spi_rxn < 16) { spgv.spi_rx[(spg.spi_rxs + spg.spi_rxn) & 15] = in; spg.spi_rxn++; }
	spg.io[REG_SPI_RXSTATUS] |= 0x8000;        /* data received (the games want an interrupt per byte) */
	spi_update();
}

#ifdef IOLOG
#include <stdio.h>
#include <stdlib.h>
static void iolog(int w, uint32_t off, uint16_t d) { static int on = -1; if (on < 0) on = getenv("IOLOG") != 0; if (on && off >= 0x20 && !(off >= 0x22 && off <= 0x23)) fprintf(stderr, "IO%c %02x %04x pc %02x:%04x f%d\n", w ? 'W' : 'R', off, d, cpu.r[R_SR] & 0x3f, cpu.r[R_PC], spg.frame); }
#endif
ITCM_FN static uint16_t io_read(uint32_t off)
{
#ifdef IOLOG
	{ uint16_t io_read2(uint32_t); uint16_t v = io_read2(off); iolog(0, off, v); return v; }
}
uint16_t io_read2(uint32_t off)
{
#endif
	switch (off) {
	case REG_IOA_DATA: case REG_IOB_DATA: case REG_IOC_DATA:
		do_gpio(off, 0);
		return spg.io[off];
	case REG_VERT_LINE: return spg.vpos;
	case REG_NTSC_PAL: return spg.game && spg.game->pal;
	case REG_ADC_DATA:
		if (spg.io[REG_ADC_CTRL] & 0x0400) return (spg.adc[(spg.io[REG_ADC_CTRL] >> 4) & 3] & 0x0fff) | 0x8000;
		return spg.io[off];
	case REG_PRNG1: return clock_rng(0);
	case REG_PRNG2: return clock_rng(1);
	case REG_DATA_SEGMENT: return (cpu.r[R_SR] >> 10) & 0x3f;
	case REG_SPI_RXDATA: return spi_rx_read();
	}
	return spg.io[off];
}

#ifdef IOLOG
static void io_write2(uint32_t off, uint16_t data);
ITCM_FN static void io_write(uint32_t off, uint16_t data) { iolog(1, off, data); io_write2(off, data); }
static void io_write2(uint32_t off, uint16_t data)
#else
ITCM_FN static void io_write(uint32_t off, uint16_t data)
#endif
{
	static const uint32_t tmb1f[2][4] = { { 8, 16, 32, 64 }, { 12000, 24000, 40000, 40000 } };
	static const uint32_t tmb2f[2][4] = { { 128, 256, 512, 1024 }, { 105000, 210000, 420000, 840000 } };
	switch (off) {
	case REG_IOA_DATA: case REG_IOB_DATA: case REG_IOC_DATA:
		off++;
		/* fallthrough */
	case REG_IOA_BUFFER: case REG_IOA_ATTRIB: case REG_IOA_DIR:
	case REG_IOB_BUFFER: case REG_IOB_ATTRIB: case REG_IOB_DIR:
	case REG_IOC_BUFFER: case REG_IOC_DIR: case REG_IOC_ATTRIB: case REG_IOC_MASK:
		spg.io[off] = data;
		do_gpio(off, 1);
		break;
	case REG_TIMEBASE_SETUP: {
		spg.io[off] = data;
		int hi = (data >> 4) & 1;
		spg.tmb_period[0] = tmb1f[hi][data & 3];
		spg.tmb_period[1] = tmb2f[hi][(data >> 2) & 3];
		spg.tmb_acc[0] = spg.tmb_acc[1] = 0;
		break;
	}
	case REG_TIMEBASE_CLEAR: spg.div2k = spg.div1k = spg.div4hz = 0; break;
	case REG_TIMERA_DATA: spg.io[off] = data; spg.timer_a_preload = data; break;
	case REG_TIMERA_CTRL: spg.io[off] = data; timer_ab_rate(data); break;
	case REG_TIMERA_IRQCLR: IRQ_ST &= ~0x0800; break;
	case REG_TIMERB_DATA: spg.io[off] = data; spg.timer_b_preload = data; break;
	case REG_TIMERB_CTRL: spg.io[off] = data; if (spg.io[REG_TIMERB_ON] == 1) timer_c_rate(); break;
	case REG_TIMERB_ON:
		spg.io[off] = data & 1;
		if (data & 1) timer_c_rate(); else spg.c_period = 0;
		break;
	case REG_TIMERB_IRQCLR: IRQ_ST &= ~0x0400; break;
	case REG_INT_CTRL: spg.io[off] = data; break;
	case REG_INT_CLEAR: IRQ_ST &= ~data; break;
	case REG_WATCHDOG_CLEAR: break;
	case REG_ADC_CTRL: {
		uint16_t old = spg.io[off];
		spg.io[off] = data & ~0x2000;
		if ((old & 0x2000) && (data & 0x2000)) { spg.io[off] &= ~0x2000; IRQ_ST &= ~0x2000; }
		if (spg.io[off] & 1) {
			spg.io[off] |= 0x2000;
			uint32_t ch = (spg.io[off] >> 4) & 3;
			if (!(old & 0x1000) && (spg.io[off] & 0x1000)) {
				spg.io[off] &= ~0x3000;
				spg.io[REG_ADC_DATA] = (spg.adc[ch] & 0x0fff) | 0x8000; /* immediate conversion */
				spg.io[off] |= 0x2000;
				if (spg.io[off] & 0x0200) IRQ_ST |= 0x2000;
			}
			if (data & 0x0400) spg.io[REG_ADC_DATA] = (spg.adc[ch] & 0x0fff) | 0x8000;
		}
		break;
	}
	case REG_PRNG1: spg.io[off] = data & 0x7fff; break;
	case REG_PRNG2: spg.io[off] = data & 0x7fff; break;
	case REG_FIQ_SEL: spg.io[off] = data; spg.fiq_vector = data & 7; break;
	case REG_DATA_SEGMENT: cpu.r[R_SR] = (cpu.r[R_SR] & 0x03ff) | ((data & 0x3f) << 10); break;
	case REG_I2C_CMD: {
		spg.io[off] = data;
		uint16_t addr = ((spg.io[REG_I2C_ADDR] & 0x06) << 7) | (uint8_t)spg.io[REG_I2C_SUBADDR];
		if (data & 0x40) spg.io[REG_I2C_DATA_IN] = spgv.eep_data[addr & 0x7ff];
		else { spgv.eep_data[addr & 0x7ff] = spg.io[REG_I2C_DATA_OUT]; spg.eep.dirty = 1; }
		spg.io[REG_I2C_STATUS] |= 1;
		break;
	}
	case REG_I2C_STATUS: spg.io[off] &= ~data; break;
	case REG_SPI_CTRL: spi_ctrl_w(data); break;
	case REG_SPI_TXDATA: spg.io[off] = data; if (spg.io[REG_SPI_CTRL] & 0x8000) spi_tx((uint8_t)data); break;
	case REG_SPI_RXSTATUS: case REG_SPI_TXSTATUS: spi_status_w(off, data); break;
	case REG_SPI_MISC: spg.io[off] = (spg.io[off] & ~0x0300) | (data & 0x0300); break;
	default: spg.io[off] = data; break;
	}
	update_cpu_irqs();
}

/* ---------------------------------------------------------------- video */

static void sprite_dma(uint32_t len)
{
	uint32_t src = spg.vregs[0x70] & 0x3fff;
	uint32_t dst = spg.vregs[0x71];
	for (uint32_t j = 0; j < len; j++) {
		uint32_t d = dst + j;
		if (d < 0x400) spgv.vram[0x400 + d] = spg_mem_read(src + j);
	}
	spg.vregs[0x72] = 0;
	if (VIRQ_EN & 4) VIRQ_ST |= 4;
}

ITCM_FN static uint16_t video_read(uint32_t off)
{
	switch (off) {
	case 0x38: return spg.vpos;
	case 0x3e: case 0x3f: return 0;
	}
	return spg.vregs[off];
}

ITCM_FN static void video_write(uint32_t off, uint16_t data)
{
	switch (off) {
	case 0x10: case 0x16: spg.vregs[off] = data & 0x01ff; break;
	case 0x11: case 0x17: spg.vregs[off] = data & 0x00ff; break;
	case 0x2a: spg.vregs[off] = data & 3; break;
	case 0x30: spg.vregs[off] = data & 0xff; break;
	case 0x36: case 0x37: spg.vregs[off] = data & 0x1ff; break;
	case 0x39: spg.vregs[off] = data & 1; break;
	case 0x3d: spg.vregs[off] = data & 0xf; break;
	case 0x3e: case 0x3f: break;
	case 0x62: VIRQ_EN = data & 7; break;
	case 0x63: VIRQ_ST &= ~data; break;
	case 0x70: spg.vregs[off] = data & 0x3fff; break;
	case 0x71: spg.vregs[off] = data & 0x03ff; break;
	case 0x72: { uint16_t l = data & 0x3ff; sprite_dma(l ? l : 0x400); break; }
	default: spg.vregs[off] = data; break;
	}
	update_cpu_irqs();
}

/* ----------------------------------------------------------- system dma */

/* source words [s, s+n) as a contiguous pointer, or 0 (n is clipped to the contiguous part) */
static inline __attribute__((always_inline)) const uint16_t *dma_src(uint32_t s, uint32_t *n)
{
	if (s < 0x2800) { if (*n > 0x2800 - s) *n = 0x2800 - s; return &spgm.ram[s]; }
	if (s >= 0x2900 && s < 0x3000) { if (*n > 0x3000 - s) *n = 0x3000 - s; return &spgv.vram[s - 0x2800]; }
	if (s < 0x4000) return 0;
#ifdef SPG_PAGED_ROM
	uint32_t room = (1u << ROM_PAGE_SHIFT) - (s & ((1u << ROM_PAGE_SHIFT) - 1));
	if (*n > room) *n = room;
	const uint16_t *p = rom_pages[s >> ROM_PAGE_SHIFT];
	if (!p) { rom_miss(s); p = rom_pages[s >> ROM_PAGE_SHIFT]; }
	return p ? p + (s & ((1u << ROM_PAGE_SHIFT) - 1)) : 0;
#else
	if ((s & spg.rom_mask) != s) return 0;
	if (*n > spg.rom_mask + 1 - s) *n = spg.rom_mask + 1 - s;
	return spg.rom + s;
#endif
}

ITCM_FN static void cpu_dma(uint32_t len)
{
	uint32_t src = ((spg.dma[1] & 0x3f) << 16) | spg.dma[0];
	uint32_t dst = spg.dma[3] & 0x3fff;
	/* runs of plain memory to plain memory are copied directly (same result as word by word) */
	for (uint32_t j = 0; j < len; ) {
		uint32_t d = (dst + j) & 0x3fff, sa = (src + j) & 0x3fffff, n = len - j;
		uint16_t *dp = 0;
		if (d < 0x2800) { if (n > 0x2800 - d) n = 0x2800 - d; dp = &spgm.ram[d]; }
		else if (d >= 0x2900 && d < 0x3000) { if (n > 0x3000 - d) n = 0x3000 - d; dp = &spgv.vram[d - 0x2800]; }
		const uint16_t *sp = dp ? dma_src(sa, &n) : 0;
		if (!sp) { spg_write(d, spg_mem_read(sa)); j++; continue; }
		if (((uintptr_t)dp ^ (uintptr_t)sp) & 2 || (sp < dp && sp + n > dp)) {
			for (uint32_t k = 0; k < n; k++) dp[k] = sp[k];      /* forward, like the hardware */
		} else {
			uint16_t *q = dp; const uint16_t *r = sp; uint32_t m = n;
			if ((uintptr_t)q & 2) { *q++ = *r++; m--; }
			uint32_t *q32 = (uint32_t *)q; const uint32_t *r32 = (const uint32_t *)r;
			for (; m >= 8; m -= 8, q32 += 4, r32 += 4) { uint32_t a = r32[0], b = r32[1], c = r32[2], e = r32[3]; q32[0] = a; q32[1] = b; q32[2] = c; q32[3] = e; }
			for (; m >= 2; m -= 2) *q32++ = *r32++;
			if (m) *(uint16_t *)q32 = *(const uint16_t *)r32;
		}
		j += n;
	}
	src += len;
	spg.dma[0] = (uint16_t)src;
	spg.dma[1] = (src >> 16) & 0x3f;
	spg.dma[2] = 0;
	spg.dma[3] = (dst + len) & 0x3fff;
}

/* ------------------------------------------------------------ memory map */

uint16_t spg_mem_read(uint32_t a)
{
	a &= 0x3fffff;
	if (a >= 0x4000) return rom_rd(a);
	if (a < 0x2800) return spgm.ram[a];
	return spg_read(a);
}

#ifdef RDHIST
unsigned rdhist[0x4000];
#endif
ITCM_FN uint16_t spg_read(uint32_t a)
{
#ifdef RDHIST
	rdhist[a & 0x3fff]++;
#endif
	if (a < 0x2800) return spgm.ram[a];
	if (a < 0x2900) return video_read(a - 0x2800);
	if (a < 0x3000) return spgv.vram[a - 0x2800];
	if (a < 0x3800) {
		uint32_t off = a - 0x3000;
		if (off == 0x404) return spg.beat_base;
		if (off == 0x405) return spg.beat_count;
		return fe_audio_read(off);
	}
	if (a >= 0x3d00 && a < 0x3e00) return io_read(a - 0x3d00);
	if (a >= 0x3e00 && a < 0x3e04) return (a == 0x3e02) ? 0 : spg.dma[a - 0x3e00];
	return 0;
}

ITCM_FN void spg_write(uint32_t a, uint16_t d)
{
	if (a < 0x2800) { spgm.ram[a] = d; return; }
	if (a < 0x2900) { video_write(a - 0x2800, d); return; }
	if (a < 0x3000) { spgv.vram[a - 0x2800] = d; return; }
	if (a < 0x3800) {
		uint32_t off = a - 0x3000;
		if (off == 0x404) { spg.beat_base = d & 0x7ff; spg.beat_base_cur = spg.beat_base; return; }
		if (off == 0x405) {
			spg.beat_count &= ~(d & 0x4000);
			spg.beat_count &= 0x4000;
			spg.beat_count |= d & ~0x4000;
			update_cpu_irqs();
			return;
		}
		fe_audio_write(off, d);
		return;
	}
	if (a >= 0x3d00 && a < 0x3e00) { io_write(a - 0x3d00, d); return; }
	if (a >= 0x3e00 && a < 0x3e04) {
		uint32_t o = a - 0x3e00;
		if (o == 2) { if (!(d & 0xc000)) cpu_dma(d); }
		else spg.dma[o] = d;
		return;
	}
	if (a >= 0x3e0000 && a < 0x400000 && spg.extram) {
#ifdef SPG_PAGED_ROM
		((uint16_t *)rom_pages[a >> ROM_PAGE_SHIFT])[a & ((1 << ROM_PAGE_SHIFT) - 1)] = d;
#else
		((uint16_t *)spg.rom)[a] = d;
#endif
	}
}

/* ------------------------------------------------------------- top level */

void spg_init(const uint16_t *rom, uint32_t rom_words)
{
	memset(&spg, 0, sizeof(spg)); memset(&spgm, 0, sizeof(spgm)); memset(&spgv, 0, sizeof(spgv));
	spg.rom = rom;
	spg.rom_mask = rom_words - 1;
	memset(spgv.eep_data, 0xff, sizeof(spgv.eep_data));
	spg.cyc_line = SPG_CYCLES_LINE;
	for (int i = 0; i < 4; i++) spg.adc[i] = 0xfff;
}

void spg_set_game(const game_t *g)
{
	spg.game = g;
	spg.eep_mask = g->eep == EEP_24C04 ? 0x1ff : g->eep == EEP_24C16 ? 0x7ff : 0;
	spg.extram = (g->map == MAP_HMBB || g->map == MAP_MK);
	spg.cyc_line = g->pal ? 2061 : SPG_CYCLES_LINE;    /* 27 MHz / (50 or 60 Hz) / 262 lines */
}

void spg_build_map(const game_t *g, const uint16_t *rom, uint32_t words, uint16_t *out)
{
	for (uint32_t a = 0; a < 0x400000; a++) {
		uint32_t r;
		switch (g->map) {
		case MAP_1M: r = a & 0x0fffff; break;
		case MAP_2M: case MAP_MK: r = a & 0x1fffff; break;
		default: r = a; break;
		}
		if (g->mirror && words && !(words & (words - 1))) r &= words - 1;
		out[a] = r < words ? rom[r] : 0;
		if ((g->map == MAP_HMBB || g->map == MAP_MK) && a >= 0x3e0000) out[a] = 0;
		else if (g->patch && r < words) game_patch(g, r, &out[a], 1);
	}
}

void spg_reset(void)
{
	const uint16_t *rom = spg.rom; uint32_t mask = spg.rom_mask; uint16_t input = spg.input;
	const game_t *game = spg.game; uint16_t adc[4]; memcpy(adc, spg.adc, sizeof(adc));
	memset(&spg, 0, sizeof(spg)); memset(&spgm, 0, sizeof(spgm)); memset(spgv.vram, 0, sizeof(spgv.vram));
	spg.rom = rom; spg.rom_mask = mask; spg.input = input; memcpy(spg.adc, adc, sizeof(adc));
	spg.cyc_line = SPG_CYCLES_LINE;
	if (game) spg_set_game(game);
	spg.eep.sdar = 1;
	spg.io[REG_EXT_MEMORY_CTRL] = 0x0028;
	spg.io[REG_PRNG1] = 0x1418;
	spg.io[REG_PRNG2] = 0x1658;
	spg.vregs[0x36] = 0xffff;
	spg.vregs[0x37] = 0xffff;
	spg.vregs[0x3c] = 0x0020;
	spg.vregs[0x42] = 0x0001;
	spg.fiq_vector = 0xff;
	{ unsp_t keep = cpu; memset(&cpu, 0, sizeof(cpu)); cpu.ram_base = keep.ram_base; memcpy(cpu.flagtab, keep.flagtab, sizeof(cpu.flagtab)); memset(cpu.ras, 0xff, sizeof(cpu.ras)); memset(cpu.dcache, 0xff, sizeof(cpu.dcache)); }
	unsp_reset();
}

#ifndef SPG_LINE_BATCH
#define SPG_LINE_BATCH 1
#endif
ITCM_FN void spg_run_frame(void)
{
	int line = 0;
	while (line < SPG_LINES) {
		spg.vpos = line;
		if (line == 0) {
			/* vblank end */
			VIRQ_ST &= ~1;
			update_cpu_irqs();
		}
		if (line == SPG_VISIBLE_LINES) {
			if (spg_hook_vblank) spg_hook_vblank();
			if (VIRQ_EN & 1) { VIRQ_ST |= 1; }
			update_cpu_irqs();
		}
		int irq_line = (spg.vregs[0x37] < 160 && spg.vregs[0x36] <= 240) ? spg.vregs[0x36] : -1;
		if (irq_line == line) {
			if (VIRQ_EN & 2) { VIRQ_ST |= 2; update_cpu_irqs(); }
		}
		/* run several lines in one go when nothing happens in between */
		int n = 1;
		if (SPG_LINE_BATCH > 1 && !spg_hook_line) {
			int next = line < SPG_VISIBLE_LINES ? SPG_VISIBLE_LINES : SPG_LINES;
			if (irq_line > line && irq_line < next) next = irq_line;
			n = next - line;
			if (n > SPG_LINE_BATCH) n = SPG_LINE_BATCH;
		}
		uint32_t cyc = spg.cyc_line * n;
		cpu.icount += cyc;
#ifdef SPG_PROF_DS
		{ extern uint32_t prof_t_cpu; extern uint32_t timer_read(void); uint32_t t = timer_read(); unsp_run(); prof_t_cpu += timer_read() - t; }
#else
		unsp_run();
#endif
		run_timers(cyc);
		run_beat(cyc);
		update_cpu_irqs();
		if (spg_hook_line) spg_hook_line(line);
		if (spg_hook_batch) spg_hook_batch();
		line += n;
	}
	spg.frame++;
}

