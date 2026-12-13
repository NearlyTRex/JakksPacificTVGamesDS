// license:GPL-2.0+
// copyright-holders:Ryan Holtz, David Haywood, Team Europe
// contains code derived from MAME (BSD-3-Clause, see LICENSE-MAME-BSD.txt)
/*
 * spgds - SunPlus SPG24x (u'nSP) emulator core, built for Nintendo DS
 *
 * Derived from the MAME implementation (unsp: GPL-2.0+, Segher Boessenkool,
 * Ryan Holtz, David Haywood; spg2xx peripherals: BSD-3-Clause, Ryan Holtz,
 * David Haywood, Jonathan Gevaryahu).  This file set is therefore GPL-2.0+.
 */
#ifndef SPG_H
#define SPG_H

#include <stdint.h>
#include "games.h"

#ifdef ARM9
#define ITCM_CODE __attribute__((section(".itcm"), long_call, noinline))
#define ITCM_FN __attribute__((section(".itcm")))
#define ITCM_BSS __attribute__((section(".itcm_bss")))
#define ITCM_RAM __attribute__((section(".itcm_ram")))
#define DTCM_DATA __attribute__((section(".dtcm")))
#define DTCM_BSS  __attribute__((section(".sbss")))
#else
#define ITCM_CODE
#define ITCM_FN
#define ITCM_BSS
#define ITCM_RAM
#define DTCM_DATA
#define DTCM_BSS
#endif

#define SPG_CPU_HZ        27000000
#define SPG_LINES         262
#define SPG_CYCLES_LINE   1717   /* 27MHz / 60 / 262 */
#define SPG_VISIBLE_LINES 240

/* input bits (port A, active high) */
#define IN_UP     0x8000
#define IN_DOWN   0x4000
#define IN_LEFT   0x2000
#define IN_RIGHT  0x1000
#define IN_A      0x0800
#define IN_B      0x0400
#define IN_MENU   0x0020

typedef struct {
	uint8_t  flagtab[16];    /* host NZCV -> guest NZSC>>6 (must stay first: JIT) */
	uint32_t r[8];          /* SP R1 R2 R3 R4 BP SR PC */
	uint32_t secbank[4];
	uint32_t enable_irq, enable_fiq, fir_move;
	uint32_t fiq, irq, sirq;
	uint32_t sb, aq, fra, bnk, ine, pri;
	int32_t  icount;
	uint32_t ram_base;       /* host address of spgm.ram (used by the JIT) */
	uint32_t jtmp;           /* JIT scratch */
	uint32_t ras_idx;        /* JIT return address stack (lpc, host continuation) */
	uint32_t ras[16][2];
	uint32_t dcache[128][2];  /* JIT level-1 dispatch cache (lpc, body address) */
	int32_t  irq_steal;       /* icount parked while a newly raised IRQ forces a block exit */
	int32_t  interp_req;      /* JIT: interpret the next instruction (fast-path guard failed) */
} unsp_t;

enum { R_SP = 0, R_R1, R_R2, R_R3, R_R4, R_BP, R_SR, R_PC };

/* bulk memory (main RAM on DS); the small hot state below lives in DTCM */
typedef struct {
	uint16_t ram[0x2800];       /* must be first: on the DS it sits at ITCM offset 0, so word a is at address 2*a */
} spgmem_t;
typedef struct {
	uint16_t vram[0x1800];    /* 0x2800-0x3fff backing (scroll/hcomp/palette/sprites + reg shadow) */
	uint8_t  eep_data[2048];  /* serial EEPROM contents (24C04: 512 bytes, 24C16: 2048 bytes) */
	/* SPI: receive FIFO and the TV Touch pad's reply */
	uint8_t  spi_rx[16];
	uint8_t  tvt_q[48];
} spgvram_t;

typedef struct {
	/* memory */
	const uint16_t *rom;      /* word addressed ROM (host endian) */
	uint32_t rom_mask;        /* in words */

	/* video */
	uint16_t vregs[0x100];
	/* io */
	uint16_t io[0x100];
	/* dma */
	uint16_t dma[4];

	/* timers */
	uint32_t sys4k_acc;       /* cycles accumulated for 4096Hz tick */
	uint32_t tmb_acc[2], tmb_period[2];
	uint32_t ab_acc, ab_period, c_acc, c_period;
	uint32_t timer_b_tick_rate, timer_b_divisor;
	uint16_t timer_a_preload, timer_b_preload;
	uint32_t div2k, div1k, div4hz;
	uint32_t rng_acc;
	uint8_t  fiq_vector;

	/* screen */
	int      vpos;
	int      frame;

	/* input */
	uint16_t input;

	/* eeprom (24C04) */
	struct {
		uint8_t page[16];
		int scl, sdaw, sdar, state, bits, shift, devsel, byteaddr, page_offset, page_written;
		int dirty;
	} eep;

	/* machine configuration */
	const game_t *game;
	uint16_t eep_mask;        /* EEPROM size - 1 (0: none) */
	uint8_t  key_mode;        /* Game-Key port A handshake state */
	uint8_t  extram;          /* RAM at 0x3e0000-0x3fffff */
	uint16_t adc[4];          /* analog inputs (12 bit) */
	uint32_t cyc_line;        /* CPU cycles per scanline (NTSC 1717, PAL 2061) */

	/* audio beat timer (runs on the CPU side) */
	uint32_t beat_acc;
	uint16_t beat_base_cur, beat_base, beat_count;
	uint8_t  irq_src_video, irq_src_audio_ch;

	/* SPI + TV Touch pad (a capacitive touchpad behind the SPI port: 12 x 8 electrodes) */
	uint8_t  spi_rxn, spi_rxs, tvt_qn, tvt_qi;
	uint8_t  tvt_touch;       /* front end: finger on the pad */
	uint16_t tvt_x, tvt_y;    /* front end: finger position, 0..4095 each */
} spg_t;

#ifdef SPG_3DS_FIXED
/* 3DS with the recompiler: guest RAM and the cpu state at fixed addresses inside the app heap (reserved by the
 * front end), so that generated code reaches them with immediate constants, like ITCM/DTCM on the DS */
#define SPG_3DS_RAM_BASE 0x08000000u
#define SPG_3DS_CPU_BASE 0x08900000u
#define cpu  (*(unsp_t *)SPG_3DS_CPU_BASE)
#define spgm (*(spgmem_t *)SPG_3DS_RAM_BASE)
#else
extern unsp_t cpu;
extern spgmem_t spgm;
#endif
extern spg_t spg;
extern spgvram_t spgv;

/* rom access hook: on DS the ROM lives in a compressed page cache */
#ifdef SPG_PAGED_ROM
extern const uint16_t *rom_pages[];
uint16_t rom_miss(uint32_t a);
#define ROM_PAGE_SHIFT 11
#define ROM_NPAGES 2048          /* 4M words / 2048 */
static inline uint16_t rom_rd(uint32_t a)
{
	const uint16_t *p = rom_pages[(a & 0x3fffff) >> ROM_PAGE_SHIFT];
	if (__builtin_expect(p != 0, 1)) return p[a & ((1 << ROM_PAGE_SHIFT) - 1)];
	return rom_miss(a & 0x3fffff);
}
#elif defined(SPG_PROFILE)
extern int prof_src; extern uint32_t prof_cnt[3][2048];
static inline uint16_t rom_rd(uint32_t a) { prof_cnt[prof_src][(a & spg.rom_mask) >> 10]++; return spg.rom[a & spg.rom_mask]; }
#else
static inline uint16_t rom_rd(uint32_t a) { return spg.rom[a & spg.rom_mask]; }
#endif

/* core api */
void spg_init(const uint16_t *rom, uint32_t rom_words);   /* rom: 4M-word address space image (PC) */
void spg_set_game(const game_t *g);
/* build the 4M-word address space image from a raw ROM for the game's memory map */
void spg_build_map(const game_t *g, const uint16_t *rom, uint32_t words, uint16_t *out);
void spg_reset(void);
void spg_run_frame(void);           /* runs one 262-line frame */
uint16_t spg_read(uint32_t a);
void spg_write(uint32_t a, uint16_t d);
void unsp_reset(void);
void unsp_run(void);
void unsp_set_irq(int line, int state);
int unsp_step(void);
void unsp_check_irqs(void);
int unsp_is_idle_loop(uint32_t br_lpc, uint32_t target);

/* frontend hooks */
extern void (*spg_hook_line)(int line);     /* called after each line is executed (for raster effects) */
extern void (*spg_hook_vblank)(void);       /* called at start of vblank (line 240) */
extern void (*spg_hook_batch)(void);        /* called after every batch of lines (cheap polling) */

/* audio: provided by the frontend (PC: local spu; DS: forwarded to ARM7) */
uint16_t fe_audio_read(uint32_t off);       /* off = addr - 0x3000 */
void fe_audio_write(uint32_t off, uint16_t d);

uint16_t spg_mem_read(uint32_t a);

#endif
