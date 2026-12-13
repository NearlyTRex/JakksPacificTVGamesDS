// license:GPL-2.0+
// copyright-holders:Team Europe
/* spgds ARM9 main: game list, settings, game loader and the emulation loop */
#include "music.h"
#include <stdint.h>
#include <string.h>
#include <stddef.h>
#include "../common/regs.h"
#include "../common/ipc.h"
#include "../../core/spg.h"
#include "../../core/games.h"
#include "../../core/jit.h"
#include "ui.h"
#include "romcache.h"
#include "storage.h"
#include "video.h"

#define VERSION "1.22"
#ifndef FORCE_STREAM
#define FORCE_STREAM 0
#endif

extern void jit_rd(void), jit_rd3(void), jit_wr(void), ic_invalidate_all(void);
extern void jit_call_block(uint32_t code);
extern void dc_clean_range(const void *p, uint32_t len);
extern void dc_flush_all(void);
/* the code buffer comes from the heap, per game: 512 KB, more when the game leaves room */
#define JIT_CODE_MIN (512 * 1024)
#define JIT_CODE_MAX (1024 * 1024)
static void ds_sync_code(void *p, uint32_t len) { dc_clean_range(p, len); ic_invalidate_all(); }
static void jit_set_buffer(uint32_t *buf, uint32_t size)
{
	jit_cfg.code_host = buf;
	jit_cfg.code_target = (uint32_t)buf;
	jit_cfg.code_size = size;
	jit_init();
}
static void jit_setup(uint32_t *buf, uint32_t size)
{
	jit_cfg.code_host = buf;
	jit_cfg.code_target = (uint32_t)buf;
	jit_cfg.code_size = size;
	jit_cfg.h_read = (uint32_t)jit_rd;
	jit_cfg.h_write = (uint32_t)jit_wr;
	jit_cfg.h_read3 = (uint32_t)jit_rd3;
	{
		extern void jit_rd4(void), jit_rd5(void), jit_rd6(void), jit_rd7(void), jit_rd8(void), jit_rd9(void);
		jit_cfg.h_readn[4] = (uint32_t)jit_rd4; jit_cfg.h_readn[5] = (uint32_t)jit_rd5; jit_cfg.h_readn[6] = (uint32_t)jit_rd6;
		jit_cfg.h_readn[7] = (uint32_t)jit_rd7; jit_cfg.h_readn[8] = (uint32_t)jit_rd8; jit_cfg.h_readn[9] = (uint32_t)jit_rd9;
	}
	{
		/* shared slow-path thunks live in ITCM (no instruction cache misses) */
		static uint32_t thunks[210] __attribute__((section(".itcm_bss"), aligned(4)));
		jit_cfg.thunk_host = thunks; jit_cfg.thunk_target = (uint32_t)thunks; jit_cfg.thunk_size = sizeof(thunks);
	}
	jit_cfg.sync_code = ds_sync_code;
	jit_cfg.h_link = (uint32_t)jit_link_c;
	jit_cfg.chain = 1;
	jit_cfg.run_block = jit_call_block;
	cpu.ram_base = (uint32_t)spgm.ram;
	jit_init();
}

/* ------------------------------------------------------------- memory */
extern uint8_t __heap_start[];
static uint8_t *heap_ptr, *heap_game;
extern uint8_t __heap_limit[];          /* DS: 0x023E0000 (IPC) */
#define HEAP_END (__heap_limit)
int dsi_mode, cpu133;
static uint32_t prof_main[16384];   /* profiler: main RAM 16 MB, 1 KB buckets (always present, so it can be switched on in game) */
static int prof_running;
static void prof_start(void);
extern uint32_t bench[16];
/* DSi / 3DS in DSi mode: main RAM is 16 MB. The program runs from the first 4 MB like on a DS; games use the
 * memory above it: 0x02440000 (after the DSi section and the launcher's argv) up to 0x02E70000 (ARM7i section). */
#define DSI_RAM_START ((uint8_t *)0x02440000)
#define DSI_RAM_END   ((uint8_t *)0x02E70000)
static uint8_t *dsi_ptr;
static uint8_t *dsi_alloc(uint32_t n)
{
	extern int dsi_mode;
	if (!dsi_mode) return 0;
	if (!dsi_ptr) dsi_ptr = DSI_RAM_START;
	uint8_t *p = (uint8_t *)(((uint32_t)dsi_ptr + 31) & ~31);
	if (p + n > DSI_RAM_END) return 0;
	dsi_ptr = p + n;
	return p;
}
static uint8_t *halloc(uint32_t n)
{
	uint8_t *p = (uint8_t *)(((uint32_t)heap_ptr + 31) & ~31);
	if (p + n > HEAP_END) return 0;
	heap_ptr = p + n;
	return p;
}

/* ------------------------------------------------------------ audio fwd */
/* Writes go to the ARM7 through a queue.  Status registers come back from the
 * ARM7, but for channels with writes still in flight we answer from a local
 * prediction (MAME starts/stops channels synchronously). */
static uint16_t ashadow[0x800];
static uint16_t pred_status, pred_stop;
static uint32_t ch_seq[16];

static inline uint16_t pending_mask(void)
{
	uint32_t rd = IPC->rd;
	uint16_t m = 0;
	for (int c = 0; c < 16; c++) if ((int32_t)(ch_seq[c] - rd) > 0) m |= 1 << c;
	return m;
}

ITCM_FN uint16_t fe_audio_read(uint32_t off)
{
	if (off == 0x40f || off == 0x40b) {
		uint16_t pm = pending_mask();
		uint16_t hw = (off == 0x40f) ? IPC->ch_status : IPC->ch_stop;
		uint16_t pr = (off == 0x40f) ? pred_status : pred_stop;
		return (hw & ~pm) | (pr & pm);
	}
	return ashadow[off & 0x7ff];
}

ITCM_FN void fe_audio_write(uint32_t off, uint16_t d)
{
	/* sample pages the mixer is missing: map them now rather than at the end of the frame */
	if (__builtin_expect(IPC->miss_rd != IPC->miss_wr, 0)) romcache_service_arm7();
	uint32_t w = IPC->wr;
	if (off == 0x400 || off == 0x40b) {
		uint16_t pm = pending_mask();
		uint16_t status = (IPC->ch_status & ~pm) | (pred_status & pm);
		uint16_t stop = (IPC->ch_stop & ~pm) | (pred_stop & pm);
		uint16_t en = (off == 0x400) ? d : ashadow[0x400];
		uint16_t changed;
		if (off == 0x400) {
			changed = ashadow[0x400] ^ d;
			for (int c = 0; c < 16; c++) {
				uint16_t m = 1 << c;
				if (!(changed & m)) continue;
				if (d & m) { if (!(stop & m)) status |= m; }
				else status &= ~m;
				ch_seq[c] = w + 1;
			}
		} else {
			uint16_t ns = stop & ~d;
			changed = stop ^ ns;
			stop = ns;
			for (int c = 0; c < 16; c++) {
				uint16_t m = 1 << c;
				if ((changed & m) && (en & m)) status |= m;
				if (changed & m) ch_seq[c] = w + 1;
			}
		}
		pred_status = status; pred_stop = stop;
	}
	if (off == 0x400) {
		/* channels starting: make sure their sample data is mapped for the ARM7 */
		uint16_t on = d & ~ashadow[0x400];
		for (int c = 0; on; c++, on >>= 1)
			if (on & 1) {
				romcache_prefetch(((uint32_t)(ashadow[c * 16 + 1] & 0x3f) << 16) | ashadow[c * 16]);
				romcache_prefetch(((uint32_t)((ashadow[c * 16 + 1] >> 6) & 0x3f) << 16) | ashadow[c * 16 + 2]);
			}
	}
	if (off != 0x40b) ashadow[off & 0x7ff] = d;
	/* sample address set on a channel (also while it plays): map its pages now */
	if (off < 0x100 && (off & 15) <= 2) {
		uint32_t c = off >> 4;
		if ((off & 15) != 2) romcache_prefetch(((uint32_t)(ashadow[c * 16 + 1] & 0x3f) << 16) | ashadow[c * 16]);
		if ((off & 15) != 0) romcache_prefetch(((uint32_t)((ashadow[c * 16 + 1] >> 6) & 0x3f) << 16) | ashadow[c * 16 + 2]);
	}
	while ((uint32_t)(w - IPC->rd) >= IPC_QUEUE_SIZE - 1) ;   /* queue full: wait for the ARM7 */
	IPC->queue[w & (IPC_QUEUE_SIZE - 1)] = (off << 16) | d;
	IPC->wr = w + 1;
}

static void audio_reset(void)
{
	IPC->mute = 1;
	IPC->reset_req++;
	IPC->underruns = 0;
	for (uint32_t i = 0; i < 2000000 && IPC->reset_ack != IPC->reset_req; i++) ;
	memset(ashadow, 0, sizeof(ashadow));
	pred_status = pred_stop = 0;
	memset(ch_seq, 0, sizeof(ch_seq));
	for (int c = 0; c < 16; c++) ch_seq[c] = IPC->wr;
}

/* ------------------------------------------------------------- timing */
static void timer_start(void)
{
	TM0CNT_H = 0; TM1CNT_H = 0;
	TM0CNT_L = 0; TM1CNT_L = 0;
	TM1CNT_H = 0x84;   /* cascade, enable */
	TM0CNT_H = 0x80;   /* 33.5MHz, enable */
}
uint32_t prof_t_cpu, prof_ops;
ITCM_FN uint32_t timer_read(void)
{
	uint16_t hi, lo, hi2;
	do { hi = TM1CNT_L; lo = TM0CNT_L; hi2 = TM1CNT_L; } while (hi != hi2);
	return ((uint32_t)hi << 16) | lo;
}
#define TICKS_MS 33514u

uint32_t prof_t_video, prof_t_vbl;
static int video_skip;
/* vblank interrupt: presents the frame prepared by the emulation while it keeps running */
static volatile int irq_present;
volatile uint32_t vbl_count;
uint32_t prof_t_wait;
void vblank_irq(void)
{
	vbl_count++;
	if (irq_present && frame_pending && !video_building) video_vblank();
}
extern void irq_entry(void), irq_enable_cpu(void), cpu_halt(void);
static void irq_init(void)
{
	*(volatile uint32_t *)0x0B003FFC = (uint32_t)irq_entry;
	IE = 1 | (1u << 16);       /* vblank, IPC sync (the ARM7 needs a sample page) */
	IPCSYNC = 1 << 14;
	DISPSTAT |= 8;
	IME = 1;
	irq_enable_cpu();
}
/* game picture (main engine) on the upper or lower screen */
static void apply_swap(int ingame)
{
	extern int cfg_swap_now(void);
	if (ingame && cfg_swap_now()) POWCNT1 &= ~0x8000; else POWCNT1 |= 0x8000;
}
static void service_arm7_poll(void)
{
	if (__builtin_expect(IPC->miss_rd != IPC->miss_wr, 0)) romcache_service_arm7();
}
static void video_frame_timed(void)
{
	if (video_skip) return;
	uint32_t t = timer_read();
	/* A frame that is still waiting for its vblank is superseded by this one: its uploads stay
	   queued and go out together with ours, so emulation never stalls on the display.
	   Only wait when the staging buffer is getting full. */
	if (video_stage_fill()) while (frame_pending && irq_present) ;
	uint32_t tw = timer_read();
	prof_t_wait += tw - t;
	t = tw;
	video_building = 1;
	video_frame();
	video_building = 0;
	prof_t_video += timer_read() - t;
}

#define DS_FRAME_TICKS 560190u   /* 33513982 Hz / 59.8261 Hz */

/* ------------------------------------------------------------- input */
static uint16_t keys_now, keys_prev, keys_rep;
static uint32_t rep_timer;
static void poll_keys(void)
{
	keys_prev = keys_now;
	keys_now = (~KEYINPUT & 0x3ff) | ((~IPC->keys_ext & 3) << 10);   /* X/Y come from the ARM7 */
	/* auto-repeat for menus */
	uint16_t pressed = keys_now & ~keys_prev;
	keys_rep = pressed;
	if (keys_now & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT)) {
		if (pressed) rep_timer = 0;
		else if (++rep_timer > 20 && (rep_timer & 3) == 0) keys_rep |= keys_now & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT);
	}
}
static inline int pressed(uint16_t k) { return (keys_rep & k) != 0; }

static void wait_vblank(void)
{
	while (VCOUNT >= 192) ;
	while (VCOUNT < 192) ;
}

/* ----------------------------------------------------------- settings */
static struct {
	int32_t display;     /* 0 = screen fit, 1 = native 1:1, 2 = custom size */
	int32_t offx, offy;  /* visible part when cropped (0..64, 0..48) */
	int32_t stats;       /* performance overlay on the bottom screen */
	int32_t frameskip;   /* 0 off, 1 auto, 2 max */
	int32_t zoom;        /* custom size in percent (50..100) */
	int32_t sound;       /* 0 = sound off (mixer idle) */
	int32_t swap;        /* game on the lower screen */
	int32_t profile;     /* sample where the time goes; JKDSPROF.BIN is written when leaving the game */
} cfg = { 1, 32, 24, 0, 1, 90, 1, 0, 0 };
static int cfg_pct(void) { return cfg.display == 1 ? 100 : cfg.display == 2 ? cfg.zoom : 80; }
static void cfg_check(void)
{
	if (cfg.display < 0 || cfg.display > 2) cfg.display = 1;
	if (cfg.zoom < 50 || cfg.zoom > 100) cfg.zoom = 90;
	if (cfg.offx < 0 || cfg.offx > 64) cfg.offx = 32;
	if (cfg.offy < 0 || cfg.offy > 48) cfg.offy = 24;
	if (cfg.frameskip < 0 || cfg.frameskip > 2) cfg.frameskip = 1;
	cfg.stats = cfg.stats != 0; cfg.sound = cfg.sound != 0; cfg.swap = cfg.swap != 0; cfg.profile = cfg.profile == 1;
}

/* ------------------------------------------------------------- archive */
typedef struct { char id[16]; uint32_t off, len, words, crc; } arc_ent_t;
static uint32_t arc_base, arc_save;   /* arc_save: offset of the EEPROM save slots (0 = none) */
static arc_ent_t *arc;
static int arc_count;
typedef struct { const game_t *g; const arc_ent_t *e; uint32_t fclus, fsize; } entry_t;   /* e = 0: ROM image file */
static entry_t list[128];
static int nlist;

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int title_cmp(const char *a, const char *b)
{
	while (*a && lower(*a) == lower(*b)) { a++; b++; }
	return lower(*a) - lower(*b);
}

static int archive_open(void)
{
	/* the archive follows the ROM data of the file we actually opened */
	static uint8_t nh[512] __attribute__((aligned(32)));
	static uint8_t hdr[16] __attribute__((aligned(32)));
	uint32_t used = *(volatile uint32_t *)0x02FFFE80;
	if (storage_read(0, nh, 512)) used = *(uint32_t *)(nh + 0x80);
	arc_base = (used + 511) & ~511u;
#define ARC_OK(h) (!memcmp(h, "SPGDSARC", 8) && *(uint32_t *)((h) + 8) >= 1 && *(uint32_t *)((h) + 8) <= 2 && *(uint32_t *)((h) + 12) >= 1 && *(uint32_t *)((h) + 12) <= 128)
	int found = storage_read(arc_base, hdr, 16) && ARC_OK(hdr);
	if (!found) {
		/* fall back: look for the magic in the first few MB (512 byte steps) */
		for (uint32_t o = 0x8000; o < 0x80000 && !found; o += 512)
			if (storage_read(o, hdr, 16) && ARC_OK(hdr)) { arc_base = o; found = 1; }
	}
	if (!found) return 0;
	uint32_t ver = *(uint32_t *)(hdr + 8);
	arc_count = *(uint32_t *)(hdr + 12);
	if (arc_count <= 0 || arc_count > 128) return 0;
	uint32_t tab = 16;
	if (ver >= 2) {
		static uint32_t h2[4] __attribute__((aligned(32)));
		storage_read(arc_base + 16, h2, 16);
		arc_save = h2[0];
		tab = 32;
	}
	arc = (arc_ent_t *)halloc(arc_count * sizeof(arc_ent_t));
	if (!storage_read(arc_base + tab, arc, arc_count * sizeof(arc_ent_t))) return 0;
	return arc_count > 0;
}

/* ------------------------------------------------- ROM folder on the card */
static void message(const char *a, const char *b);
static void progress(int pct);
#include "romdb.h"
static char rom_dir[128];                  /* "" = the folder of the .nds */
static struct { uint16_t db; uint32_t clus, size; } found[128];
static int nfound;
static int dir_changed;

static uint32_t crc_tab[256];
static uint32_t crc32_upd(uint32_t c, const uint8_t *p, uint32_t n)
{
	if (!crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1; crc_tab[i] = v; }
	while (n--) c = crc_tab[(c ^ *p++) & 0xff] ^ (c >> 8);
	return c;
}

/* CRC cache (JKDSROMS.DAT next to the .nds): file (first cluster, size) -> CRC, so a start needs no reading */
#define RC_MAX 1000
static struct { uint32_t clus, size, crc; } rcache[RC_MAX];
static int nrcache, rcache_dirty;
static void rcache_load(void)
{
	int created;
	nrcache = 0;
	storage_file_select(1);
	if (storage_sav_open("JKDSROMSDAT", 12288 + 512, &created) && !created) {
		static uint32_t hb[128] __attribute__((aligned(32)));
		if (storage_sav_read(0, hb, 512) && hb[0] == 0x31435244 && hb[1] <= RC_MAX) {
			if (storage_sav_read(512, rcache, 12288)) nrcache = hb[1];
		}
	}
	storage_file_select(0);
}
static void rcache_store(void)
{
	if (!rcache_dirty) return;
	int created;
	storage_file_select(1);
	if (storage_sav_open("JKDSROMSDAT", 12288 + 512, &created)) {
		static uint32_t hb[128] __attribute__((aligned(32)));
		memset(hb, 0, sizeof(hb)); hb[0] = 0x31435244; hb[1] = nrcache;
		storage_sav_write(0, hb, 512);
		storage_sav_write(512, rcache, 12288);
	}
	storage_file_select(0);
	rcache_dirty = 0;
}

static struct { uint32_t clus, size; } cand[512];
static int ncand;
static int size_known(uint32_t sz) { for (int i = 0; i < NROMDB; i++) if (romdb[i].size == sz) return 1; return 0; }
static int scan_cb(void *ctx, const char *name, int is_dir, uint32_t clus, uint32_t size)
{
	(void)ctx; (void)name;
	if (!is_dir && clus >= 2 && size_known(size) && ncand < 512) { cand[ncand].clus = clus; cand[ncand].size = size; ncand++; }
	return 1;
}
static void scan_roms(void)
{
	nfound = 0;
	uint32_t dir;
	if (rom_dir[0]) { if (!storage_dir_resolve(rom_dir, &dir)) return; }
	else dir = storage_nds_dir();
	ncand = 0;
	storage_list_dir(dir, scan_cb, 0);
	if (!ncand) return;
	rcache_load();
	uint8_t *buf = HEAP_END - 0x10000;        /* free at this point (the JIT placeholder is not in use) */
	for (int i = 0; i < ncand; i++) {
		uint32_t crc = 0; int have = 0;
		for (int k = 0; k < nrcache; k++) if (rcache[k].clus == cand[i].clus && rcache[k].size == cand[i].size) { crc = rcache[k].crc; have = 1; break; }
		if (!have) {
			char t[48]; ui_fmt(t, sizeof t, "Checking file %d of %d", i + 1, ncand);
			message("Scanning the ROM folder...", t);
			progress(i * 100 / ncand);
			if (!storage_rom_open(cand[i].clus, cand[i].size)) continue;
			uint32_t sz = cand[i].size;
			/* quick fingerprint: 16 KB at the start, the middle and the end */
			int ok = storage_rom_read(0, buf, 0x4000) && storage_rom_read(sz / 2, buf + 0x4000, 0x4000) && storage_rom_read(sz - 0x4000, buf + 0x8000, 0x4000);
			if (!ok) continue;
			uint32_t fp = crc32_upd(0xffffffffu, buf, 0xC000) ^ 0xffffffffu;
			int nm = 0, km = -1;
			for (int k = 0; k < NROMDB; k++) if (romdb[k].size == sz && romdb[k].fp == fp) { nm++; km = k; }
			if (nm == 1) crc = romdb[km].crc;
			else if (nm > 1) {
				/* two images with the same fingerprint (prototype sets): full CRC */
				uint32_t c = 0xffffffffu;
				for (uint32_t o = 0; o < sz && ok; o += 0x10000) {
					uint32_t n = sz - o < 0x10000 ? sz - o : 0x10000;
					ok = storage_rom_read(o, buf, (n + 511) & ~511u);
					c = crc32_upd(c, buf, n);
				}
				if (!ok) continue;
				crc = c ^ 0xffffffffu;
			} else crc = 0;                     /* not a supported ROM (remembered, so it is not read again) */
			if (nrcache < RC_MAX) { rcache[nrcache].clus = cand[i].clus; rcache[nrcache].size = cand[i].size; rcache[nrcache].crc = crc; nrcache++; rcache_dirty = 1; }
		}
		for (int k = 0; k < NROMDB; k++)
			if (romdb[k].crc == crc && romdb[k].size == cand[i].size && nfound < 128) {
				int dup = 0;
				for (int j = 0; j < nfound; j++) if (found[j].db == k) dup = 1;
				if (!dup) { found[nfound].db = k; found[nfound].clus = cand[i].clus; found[nfound].size = cand[i].size; nfound++; }
				break;
			}
	}
	rcache_store();
}

/* the game list: ROM files from the folder, plus games appended to the .nds (older builds / the builder) */
static void list_add(const game_t *g, const arc_ent_t *e, uint32_t clus, uint32_t size)
{
	for (int i = 0; i < nlist; i++) if (list[i].g == g) return;
	if (nlist >= 128) return;
	list[nlist].g = g; list[nlist].e = e; list[nlist].fclus = clus; list[nlist].fsize = size;
	int j = nlist++;
	while (j > 0 && title_cmp(list[j - 1].g->title, list[j].g->title) > 0) {
		entry_t t = list[j]; list[j] = list[j - 1]; list[j - 1] = t; j--;
	}
	/* extra entries that use the same ROM (patched variants) */
	for (int i = 0; i < game_count; i++)
		if (game_table[i].alias && !strcmp(game_table[i].alias, g->id)) list_add(&game_table[i], e, clus, size);
}
static void build_list(void)
{
	nlist = 0;
	for (int i = 0; i < nfound; i++) { const game_t *g = game_find(romdb[found[i].db].id); if (g) list_add(g, 0, found[i].clus, found[i].size); }
	for (int i = 0; i < arc_count; i++) {
		char id[17]; memcpy(id, arc[i].id, 16); id[16] = 0;
		const game_t *g = game_find(id);
		if (g) list_add(g, &arc[i], 0, 0);
	}
}

/* ------------------------------------------------------------- screens */
#define LIST_Y    23
#define LIST_ROWH 15
#define LIST_ROWS 10
static int sel, scroll;

/* footer with button hints: items = "A\0Start\0X\0Settings\0\0" */
static void footer(int s, int y, const char *items)
{
	ui_rect(s, 0, y, 256, 192 - y, C_FOOT);
	ui_rect(s, 0, y, 256, 1, C_LINE);
	int x = 8, by = y + (192 - y - 13) / 2 + 1;
	while (*items) {
		const char *lab = items; items += strlen(items) + 1;
		const char *txt = items; items += strlen(items) + 1;
		ui_badge(s, x, by, lab, C_LINE);
		x += ui_badgew(lab) + 4;
		x += ui_text(s, &font_body, x, by, txt, C_TEXT, 0) + 12;
	}
}

static void header(int s, const char *title, const char *right)
{
	ui_rect(s, 0, 0, 256, 20, C_HEAD);
	ui_rect(s, 0, 20, 256, 1, C_ACCENT);
	ui_text(s, &font_bold, 8, 3, title, C_WHITE, right ? 170 : 240);
	if (right) ui_text_r(s, &font_body, 248, 3, right, C_DIM);
}

static const char *rom_size_str(const entry_t *en, char *buf)
{
	uint32_t kb = (en->e ? en->e->words * 2 : en->fsize) / 1024;
	if (kb >= 1024) ui_fmt(buf, 16, "%d MB", (kb + 512) / 1024);
	else ui_fmt(buf, 16, "%d KB", kb);
	return buf;
}

static void controls_str(const game_t *g, char *buf, int n)
{
	if (g->in_portc) { ui_fmt(buf, n, "%s", "Touchpad (D-Pad), button"); return; }
	const inmap_t *m = g->in;
	ui_fmt(buf, n, "%s%s%s%s%s%s%s", (m->up || g->adc) ? "D-Pad" : "", m->a ? ", A" : "", m->b ? ", B" : "",
		m->x ? ", X" : "", m->y ? ", Y" : "", (m->l || m->r) ? ", L/R" : "", m->start ? ", Start" : "");
}

static void top_menu_screen(const entry_t *en)
{
	ui_top_show();
	ui_clear(UI_TOP, C_BG);
	/* banner */
	ui_rect(UI_TOP, 0, 0, 256, 34, C_HEAD);
	ui_rect(UI_TOP, 0, 34, 256, 2, C_ACCENT);
	int x = 10 + ui_text(UI_TOP, &font_logo, 10, 5, "JAKKS ", C_GOLD, 0);
	ui_text(UI_TOP, &font_logo, x, 5, "TV Games", C_WHITE, 0);
	ui_text_r(UI_TOP, &font_small, 248, 6, "Nintendo DS", C_DIM);
	ui_text_r(UI_TOP, &font_small, 248, 18, "v" VERSION, C_DIM);
	if (en) {
		const game_t *g = en->g;
		ui_rect(UI_TOP, 8, 44, 240, 120, C_PANEL);
		int y = ui_wrap(UI_TOP, &font_title, 16, 50, 224, g->title, C_WHITE, 18, 2);
		ui_rect(UI_TOP, 16, y + 4, 224, 1, C_LINE);
		y += 10;
		char buf[64];
		static const char *const lab[4] = { "Controls", "Save", "Video", "ROM" };
		const char *val[4];
		char ctl[48], rs[16];
		controls_str(g, ctl, sizeof ctl);
		if (g->adc) { ui_fmt(buf, sizeof buf, "%s (analog)", ctl); val[0] = buf; } else val[0] = ctl;
		val[1] = g->eep ? "EEPROM, auto-save" : "none";
		val[2] = g->pal ? "PAL, 50 Hz" : "NTSC, 60 Hz";
		static const char *lab_k[4] = { "Controls", "Save", "Key for", "ROM" };
		const char *const *labs = lab;
		if (g->base) { const game_t *b = game_find(g->base); val[2] = b ? b->title : g->base; labs = lab_k; }
		val[3] = rom_size_str(en, rs);
		for (int i = 0; i < 4; i++, y += 15) {
			ui_text(UI_TOP, &font_body, 16, y, labs[i], C_DIM, 0);
			ui_text(UI_TOP, &font_body, 80, y, val[i], C_TEXT, 160);
		}
	}
	footer(UI_TOP, 172, "A\0Start\0X\0Settings\0L/R\0Page\0");
	ui_flush(UI_TOP);
}


/* ------------------------------------------------------------- credits */
static const int8_t sin8[256] = { 0,3,6,9,12,16,19,22,25,28,31,34,37,40,43,46,49,51,54,57,60,63,65,68,71,73,76,78,81,83,85,88,90,92,94,96,98,100,102,104,106,107,109,111,112,113,115,116,117,118,120,121,122,122,123,124,125,125,126,126,126,127,127,127,127,127,127,127,126,126,126,125,125,124,123,122,122,121,120,118,117,116,115,113,112,111,109,107,106,104,102,100,98,96,94,92,90,88,85,83,81,78,76,73,71,68,65,63,60,57,54,51,49,46,43,40,37,34,31,28,25,22,19,16,12,9,6,3,0,-3,-6,-9,-12,-16,-19,-22,-25,-28,-31,-34,-37,-40,-43,-46,-49,-51,-54,-57,-60,-63,-65,-68,-71,-73,-76,-78,-81,-83,-85,-88,-90,-92,-94,-96,-98,-100,-102,-104,-106,-107,-109,-111,-112,-113,-115,-116,-117,-118,-120,-121,-122,-122,-123,-124,-125,-125,-126,-126,-126,-127,-127,-127,-127,-127,-127,-127,-126,-126,-126,-125,-125,-124,-123,-122,-122,-121,-120,-118,-117,-116,-115,-113,-112,-111,-109,-107,-106,-104,-102,-100,-98,-96,-94,-92,-90,-88,-85,-83,-81,-78,-76,-73,-71,-68,-65,-63,-60,-57,-54,-51,-49,-46,-43,-40,-37,-34,-31,-28,-25,-22,-19,-16,-12,-9,-6,-3 };
#define CR_RGB(r, g, b) (((r) >> 3) | (((g) >> 3) << 5) | (((b) >> 3) << 10))
extern uint8_t *video_scratch(void);
static uint8_t cr_mask[256 * 192];          /* top screen text: (fg family << 3) | alpha (0 = none) */
static uint16_t cr_mix(const uint8_t *a, const uint8_t *b, int num, int den)
{
	int c[3];
	for (int k = 0; k < 3; k++) c[k] = (a[k] * num + b[k] * (den - num)) / den;
	return CR_RGB(c[0], c[1], c[2]);
}
typedef struct { const ui_font_t *f; uint8_t col, gap; const char *t; } cr_line_t;
static void credits(void)
{
	/* ---- top screen layout, rendered once into a mask */
	uint8_t *top = video_scratch();
	ui_top_show();
	MASTER_BRIGHT = (2 << 14) | 16; SUB_MASTER_BRIGHT = (2 << 14) | 16;
	ui_clear(UI_TOP, C_BLACK);
	{
		int w = ui_textw(&font_logo, "JAKKS ") + ui_textw(&font_logo, "TV Games");
		int x = 128 - w / 2;
		x += ui_text(UI_TOP, &font_logo, x, 22, "JAKKS ", C_GOLD, 0);
		ui_text(UI_TOP, &font_logo, x, 22, "TV Games", C_WHITE, 0);
		ui_text_c(UI_TOP, &font_body, 128, 50, "for Nintendo DS", C_TEXT);
		ui_rect(UI_TOP, 98, 70, 60, 2, C_GOLD);
		ui_text_c(UI_TOP, &font_small, 128, 80, "Version " VERSION, C_DIM);
		ui_text_c(UI_TOP, &font_small, 128, 118, "BASED ON", C_DIM);
		ui_text_c(UI_TOP, &font_title, 128, 130, "MAME", C_WHITE);
		ui_text_c(UI_TOP, &font_small, 128, 160, "Ported to Nintendo DS by Team Europe, 2026", C_TEXT);
	}
	/* text pixels as a list: (offset, palette base) */
	static uint32_t tp[12000]; int ntp = 0;
	for (int i = 0; i < 256 * 192; i++) {
		int v = top[i], m = 0;
		if (v >= 8 && v < 16) m = ((v - 8) << 3) | 4;
		else if (v >= 16) { int r = v - 16; m = ((r / 24) << 3) | (r % 3 + 1); }
		cr_mask[i] = m;
		if (m && ntp < 12000) {
			int f = m >> 3; if (f > 3) f = 3;
			tp[ntp++] = (uint32_t)i | ((uint32_t)(64 + ((f * 4 + (m & 7) - 1) << 2)) << 16);
		}
	}
	/* ---- top palette: 0..47 animated sky, 48..50 stars, 64..127 text (fg 0..3 x alpha 1..4 x shine 0..3) */
	static const uint8_t fgc[4][3] = { { 0xff, 0xff, 0xff }, { 0xff, 0xcc, 0x33 }, { 0xd2, 0xd8, 0xec }, { 0x8c, 0x96, 0xba } };
	static const uint8_t white[3] = { 0xff, 0xff, 0xff }, sky[3] = { 0x10, 0x14, 0x2c };
	for (int f = 0; f < 4; f++)
		for (int a = 1; a <= 4; a++)
			for (int s = 0; s < 4; s++) {
				uint8_t c[3]; uint16_t lit = cr_mix(white, fgc[f], s, 5);
				c[0] = (lit & 31) << 3; c[1] = ((lit >> 5) & 31) << 3; c[2] = ((lit >> 10) & 31) << 3;
				BG_PALETTE[64 + ((f * 4 + a - 1) << 2) + s] = cr_mix(c, sky, a, 4);
			}
	BG_PALETTE[48] = CR_RGB(0x50, 0x5a, 0x80); BG_PALETTE[49] = CR_RGB(0x9a, 0xa6, 0xd0); BG_PALETTE[50] = CR_RGB(0xff, 0xff, 0xff);
	enum { NSTAR = 90 };
	static int32_t sx[NSTAR]; static uint8_t sy[NSTAR], sl[NSTAR];
	uint32_t rnd = 0x1234567;
	for (int i = 0; i < NSTAR; i++) {
		rnd = rnd * 1103515245 + 12345; sx[i] = (int32_t)((rnd >> 8) & 0xff) << 8;
		rnd = rnd * 1103515245 + 12345; sy[i] = (rnd >> 16) % 192;
		rnd = rnd * 1103515245 + 12345; sl[i] = (rnd >> 16) % 3;
	}

	/* ---- bottom screen: scrolling credits */
	static const cr_line_t L[] = {
		{ &font_title, C_GOLD, 0, "JAKKS TV Games DS" },
		{ &font_body, C_TEXT, 0, "SPG2xx TV game emulator for Nintendo DS" },
		{ &font_small, C_DIM, 22, "Version " VERSION },
		{ &font_small, C_DIM, 0, "BASED ON" },
		{ &font_title, C_WHITE, 2, "MAME" },
		{ &font_body, C_TEXT, 0, "The emulation is derived from the SPG2xx" },
		{ &font_body, C_TEXT, 22, "and JAKKS Pacific drivers of MAME." },
		{ &font_small, C_DIM, 0, "MADE POSSIBLE BY" },
		{ &font_body, C_TEXT, 4, "the outstanding work of" },
		{ &font_title, C_GOLD, 0, "David Haywood" },
		{ &font_title, C_GOLD, 0, "Ryan Holtz" },
		{ &font_title, C_GOLD, 0, "Segher Boessenkool" },
		{ &font_title, C_GOLD, 4, "Jonathan Gevaryahu" },
		{ &font_body, C_TEXT, 0, "This emulator would not exist without" },
		{ &font_body, C_TEXT, 22, "their work on the SPG2xx platform in MAME." },
		{ &font_small, C_DIM, 0, "PORTED TO NINTENDO DS BY" },
		{ &font_title, C_WHITE, 0, "Team Europe" },
		{ &font_body, C_TEXT, 22, "2026" },
		{ &font_small, C_DIM, 0, "SPECIAL THANKS" },
		{ &font_body, C_TEXT, 0, "The MAME team and all its contributors" },
		{ &font_body, C_TEXT, 22, "The Nintendo DS homebrew community" },
		{ &font_small, C_DIM, 0, "LICENSE" },
		{ &font_body, C_TEXT, 0, "Free software under the GNU General" },
		{ &font_body, C_TEXT, 0, "Public License, version 2 or later." },
		{ &font_body, C_TEXT, 22, "The source code is part of the release." },
		{ &font_small, C_DIM, 2, "LEGAL" },
		{ &font_small, C_TEXT, 0, "MAME is a registered trademark of Gregory Ember." },
		{ &font_small, C_TEXT, 0, "JAKKS Pacific and all game titles are trademarks" },
		{ &font_small, C_TEXT, 0, "of their respective owners. This is an unofficial" },
		{ &font_small, C_TEXT, 0, "fan project, not affiliated with or endorsed by" },
		{ &font_small, C_TEXT, 0, "JAKKS Pacific, Inc. or Nintendo." },
	};
	enum { NL = sizeof(L) / sizeof(L[0]), Y0 = 21, Y1 = 175 };

	/* ---- background music: rendered into free memory (the list doesn't use the game area), two bars
	 * ahead before it starts, the rest a little every frame; one sound channel loops it */
	extern void dc_clean_range(const void *p, uint32_t len);
	uint8_t *heap_save = heap_ptr;
	heap_ptr = heap_game;
	int16_t *mus = (int16_t *)halloc(MUSIC_LEN * 2);
	int mus_done = 0;
	if (mus) {
		music_begin();
		music_render(mus, 2 * 16 * 1920);
		mus_done = 2 * 16 * 1920;
		dc_clean_range(mus, mus_done * 2);
		IPC->music_src = mus; IPC->music_len = MUSIC_LEN * 2; IPC->music_timer = MUSIC_TIMER; IPC->music_vol = 112;
		IPC->music_cmd = 1;
	}
	int total = 0;
	for (int i = 0; i < NL; i++) total += L[i].f->h + 2 + L[i].gap;
	int span = total + (Y1 - Y0);                  /* one full pass: enters at the bottom, leaves at the top */
	int32_t pos = 4 * 100;                         /* scroll position, 1/4 pixel (start with the first lines visible) */

	for (uint32_t t = 0;; t++) {
		if (mus && mus_done < MUSIC_LEN) {              /* keep rendering ahead of the playback */
			int left = music_render(mus, 6144);
			int now = MUSIC_LEN - left;
			dc_clean_range(mus + mus_done, (now - mus_done) * 2);
			mus_done = now;
		}
		/* ---------- top: animated sky, parallax stars, text with a light sweep */
		for (int i = 0; i < 48; i++) {
			int w1 = sin8[(i * 5 + t) & 255], w2 = sin8[(i * 3 - t * 2 + 64) & 255];
			int g = (w1 + w2 + 254) >> 4;          /* 0..31 */
			int r = 0x0c + (g >> 2), gg = 0x10 + (g >> 1), b = 0x26 + g + (i >> 1);
			BG_PALETTE[i] = CR_RGB(r, gg, b);
		}
		for (int y = 0; y < 192; y++) memset(top + y * 256, y / 4, 256);
		for (int i = 0; i < NSTAR; i++) {
			sx[i] -= 64 << sl[i];
			if (sx[i] < 0) sx[i] += 256 << 8;
			int x = sx[i] >> 8, y = sy[i];
			if (!cr_mask[y * 256 + x]) top[y * 256 + x] = 48 + sl[i];
		}
		int sweep = (int)(t * 3 % 700) - 150;        /* diagonal highlight position */
		for (int k = 0; k < ntp; k++) {
			uint32_t e = tp[k], o = e & 0xffff;
			int dist = (int)(o & 255) + (int)(o >> 9) - sweep; if (dist < 0) dist = -dist;
			int s = dist < 6 ? 3 : dist < 12 ? 2 : dist < 20 ? 1 : 0;
			top[o] = (e >> 16) + s;
		}
		/* ---------- bottom: credits scroller with soft edges */
		ui_rect(UI_BOT, 0, Y0, 256, Y1 - Y0, C_BG);
		int y = Y1 - pos / 4;
		for (int i = 0; i < NL; i++) {
			int h = L[i].f->h;
			if (y + h > Y0 - 4 && y < Y1 + 4) {
				int c = L[i].col, e = y - Y0 < Y1 - (y + h) ? y - Y0 : Y1 - (y + h);
				if (e < 10) c = C_DARK; else if (e < 22 && c != C_DIM) c = C_DIM;
				ui_text_c(UI_BOT, L[i].f, 128, y, L[i].t, c);
			}
			y += h + 2 + L[i].gap;
		}
		header(UI_BOT, "Credits", "v" VERSION);
		footer(UI_BOT, Y1, "B\0Back\0" SYM_UP SYM_DOWN "\0Speed\0");
		wait_vblank();
		ui_flush(UI_TOP);
		ui_flush(UI_BOT);
		/* fade in */
		if (t < 16) { MASTER_BRIGHT = (2 << 14) | (16 - t); SUB_MASTER_BRIGHT = (2 << 14) | (16 - t); }
		else if (t == 16) { MASTER_BRIGHT = 0; SUB_MASTER_BRIGHT = 0; }
		poll_keys();
		int speed = (keys_now & KEY_DOWN) ? 12 : (keys_now & KEY_UP) ? -8 : 3;
		pos += speed;
		if (pos >= span * 4) pos = 0;
		if (pos < 0) pos = 0;
		if (pressed(KEY_B) || pressed(KEY_A) || pressed(KEY_START) || pressed(KEY_Y)) break;
	}
	/* fade out (picture and music) */
	for (int i = 0; i <= 16; i += 2) {
		wait_vblank(); MASTER_BRIGHT = (2 << 14) | i; SUB_MASTER_BRIGHT = (2 << 14) | i;
		if (mus) { IPC->music_vol = 112 * (16 - i) / 16; IPC->music_cmd = 3; }
	}
	if (mus) {
		IPC->music_cmd = 2;
		for (int i = 0; i < 30 && IPC->music_cmd; i++) wait_vblank();
		heap_ptr = heap_save;
	}
	ui_clear(UI_BOT, C_BG); ui_flush(UI_BOT);
	wait_vblank();
	MASTER_BRIGHT = 0; SUB_MASTER_BRIGHT = 0;
}

static void draw_list(void)
{
	char buf[24];
	ui_clear(UI_BOT, C_BG);
	ui_fmt(buf, sizeof buf, "%d / %d", sel + 1, nlist);
	header(UI_BOT, "Games", buf);
	if (sel < scroll) scroll = sel;
	if (sel >= scroll + LIST_ROWS) scroll = sel - LIST_ROWS + 1;
	for (int r = 0; r < LIST_ROWS && scroll + r < nlist; r++) {
		int i = scroll + r, y = LIST_Y + r * LIST_ROWH;
		if (i == sel) {
			ui_rect(UI_BOT, 0, y, 249, LIST_ROWH, C_SEL);
			ui_text(UI_BOT, &font_bold, 8, y + 1, list[i].g->title, C_WHITE, 236);
		} else
			ui_text(UI_BOT, &font_body, 8, y + 1, list[i].g->title, C_TEXT, 236);
	}
	/* scroll bar */
	int th = LIST_ROWS * LIST_ROWH;
	ui_rect(UI_BOT, 251, LIST_Y, 3, th, C_LINE);
	if (nlist > LIST_ROWS) {
		int h = th * LIST_ROWS / nlist, y = LIST_Y + (th - h) * scroll / (nlist - LIST_ROWS);
		ui_rect(UI_BOT, 251, y, 3, h, C_DARK);
	}
	footer(UI_BOT, 175, SYM_UP SYM_DOWN "\0Choose\0Y\0Credits\0START\0Exit\0");   /* L/R Page is shown on the top screen */
	ui_flush(UI_BOT);
}

/* folder browser for the ROM folder; returns 1 if rom_dir was changed */
static char dl_name[160][40];
static int dl_n;
static int dir_cb(void *ctx, const char *name, int is_dir, uint32_t clus, uint32_t size)
{
	(void)ctx; (void)clus; (void)size;
	if (!is_dir || dl_n >= 160) return 1;
	strncpy(dl_name[dl_n], name, 39); dl_name[dl_n][39] = 0;
	/* sorted insert */
	int j = dl_n++;
	while (j > 0 && title_cmp(dl_name[j - 1], dl_name[j]) > 0) { char t[40]; memcpy(t, dl_name[j], 40); memcpy(dl_name[j], dl_name[j - 1], 40); memcpy(dl_name[j - 1], t, 40); j--; }
	return 1;
}
static int choose_dir(void)
{
	static char cur[128];
	strcpy(cur, rom_dir[0] ? rom_dir : "/");
	uint32_t c;
	if (!storage_dir_resolve(cur, &c)) strcpy(cur, "/");
	int sel = 0, scroll = 0, reload = 1;
	for (;;) {
		if (reload) {
			dl_n = 0;
			if (storage_dir_resolve(cur, &c)) storage_list_dir(c, dir_cb, 0);
			sel = 0; scroll = 0; reload = 0;
		}
		int root = !strcmp(cur, "/");
		int n = dl_n + (root ? 0 : 1);            /* row 0 = ".." when not at the root */
		ui_clear(UI_BOT, C_BG);
		header(UI_BOT, "ROM folder", 0);
		ui_text(UI_BOT, &font_small, 8, 24, cur, C_GOLD, 240);
		enum { ROWS = 9, Y0 = 37, RH = 14 };
		if (sel < scroll) scroll = sel;
		if (sel >= scroll + ROWS) scroll = sel - ROWS + 1;
		for (int r = 0; r < ROWS && scroll + r < n; r++) {
			int i = scroll + r, y = Y0 + r * RH, on = i == sel;
			const char *t = (!root && i == 0) ? "[ .. ]  up" : dl_name[i - (root ? 0 : 1)];
			if (on) ui_rect(UI_BOT, 0, y, 256, RH, C_SEL);
			ui_text(UI_BOT, on ? &font_bold : &font_body, 10, y + 1, t, on ? C_WHITE : C_TEXT, 236);
		}
		if (!n) ui_text(UI_BOT, &font_small, 10, Y0 + 2, "(no sub folders)", C_DIM, 0);
		footer(UI_BOT, 175, "A\0Open\0X\0Select\0Y\0.nds dir\0B\0Back\0");
		ui_flush(UI_BOT);
		for (;;) {
			wait_vblank(); poll_keys();
			if (pressed(KEY_UP) && n) { sel = (sel + n - 1) % n; break; }
			if (pressed(KEY_DOWN) && n) { sel = (sel + 1) % n; break; }
			if (pressed(KEY_LEFT) || pressed(KEY_L)) { sel -= ROWS; if (sel < 0) sel = 0; break; }
			if (pressed(KEY_RIGHT) || pressed(KEY_R)) { sel += ROWS; if (sel >= n) sel = n ? n - 1 : 0; break; }
			if (pressed(KEY_A) && n) {
				if (!root && sel == 0) { char *p = cur + strlen(cur); while (p > cur && *p != '/') p--; if (p == cur) strcpy(cur, "/"); else *p = 0; }
				else {
					const char *d = dl_name[sel - (root ? 0 : 1)];
					if (strlen(cur) + strlen(d) + 2 < sizeof(cur)) { if (!root) strcat(cur, "/"); strcat(cur, d); }
				}
				reload = 1; break;
			}
			if (pressed(KEY_X)) { int ch = strcmp(rom_dir, cur) != 0; strcpy(rom_dir, cur); return ch; }
			if (pressed(KEY_Y)) { int ch = rom_dir[0] != 0; rom_dir[0] = 0; return ch; }
			if (pressed(KEY_B)) return 0;
		}
	}
}

static void cfg_store(void);
static void settings_menu(int ingame)
{
	int item = 0;
	enum { NI = 11 };
	static const char *const help[NI] = {
		"Folder with your ROM files (MAME .bin / .u* images, not zipped). It is scanned at every start.",
		"Screen fit: whole picture. Native: pixel-perfect, crops the edges. Custom: any size from 50 to 100%.",
		"Size for Custom (1% steps). 100% = native, 80% = whole picture, below 80% with a border.",
		"Horizontal position of the visible part when the picture is cropped.",
		"Vertical position of the visible part when the picture is cropped.",
		"Show the game on the lower screen and the menu on the upper one.",
		"Auto: skips drawing some frames when too slow. Max: skips more (smoother game speed, choppier picture).",
		"Off: silent (the sound timing the games rely on keeps running).",
		"Shows speed and load figures on the lower screen while playing.",
		"For the developer: measures where the time goes and writes JKDSPROF.BIN when you quit the game.",
		"Back to the previous menu. Settings are kept in JKDSSAVE.SAV.",
	};
	for (;;) {
		ui_clear(UI_BOT, C_BG);
		header(UI_BOT, "Settings", 0);
		const char *lab[NI]; char val[NI][20];
		static const char *const dn[3] = { "Screen fit", "Native 1:1", "Custom" };
		static const char *const fs[3] = { "Off", "Auto", "Max" };
		lab[0] = "ROM folder";
		{ const char *d = rom_dir[0] ? rom_dir : "(.nds folder)"; int l = strlen(d); strncpy(val[0], l > 19 ? d + l - 19 : d, 19); val[0][19] = 0; }
		lab[1] = "Display"; strcpy(val[1], dn[cfg.display]);
		lab[2] = "Custom size"; ui_fmt(val[2], 20, "%d%%", cfg.zoom);
		lab[3] = "X offset"; ui_fmt(val[3], 20, "%d", cfg.offx);
		lab[4] = "Y offset"; ui_fmt(val[4], 20, "%d", cfg.offy);
		lab[5] = "Game screen"; strcpy(val[5], cfg.swap ? "Lower" : "Upper");
		lab[6] = "Frame skip"; strcpy(val[6], fs[cfg.frameskip]);
		lab[7] = "Sound"; strcpy(val[7], cfg.sound ? "On" : "Off");
		lab[8] = "Statistics"; strcpy(val[8], cfg.stats ? "On" : "Off");
		lab[9] = "Profiler"; strcpy(val[9], cfg.profile ? "On" : "Off");
		lab[10] = "Back"; val[10][0] = 0;
		for (int i = 0; i < NI; i++) {
			int y = 23 + i * 11;
			int on = i == item;
			int dim = (i == 2 && cfg.display != 2) || (i == 0 && ingame);
			if (on) ui_rect(UI_BOT, 0, y, 256, 11, C_SEL);
			ui_text(UI_BOT, on ? &font_bold : &font_body, 10, y - 1, lab[i], on ? C_WHITE : dim ? C_DIM : C_TEXT, 0);
			if (val[i][0]) {
				int xr = 246;
				if (on) { ui_text_r(UI_BOT, &font_body, xr, y - 1, SYM_RIGHT, C_WHITE); xr -= 14; }
				int w = ui_textw(&font_body, val[i]);
				ui_text(UI_BOT, &font_body, xr - w, y - 1, val[i], on ? C_WHITE : dim ? C_DIM : C_GOLD, 0);
				if (on) ui_text_r(UI_BOT, &font_body, xr - w - 4, y - 1, SYM_LEFT, C_WHITE);
			}
		}
		ui_rect(UI_BOT, 8, 147, 240, 27, C_PANEL);
		ui_wrap(UI_BOT, &font_small, 14, 148, 228, help[item], C_TEXT, 11, 2);
		footer(UI_BOT, 175, SYM_LEFT SYM_RIGHT "\0Change\0B\0Back\0");
		ui_flush(UI_BOT);
		for (;;) {
			wait_vblank(); poll_keys();
			if (ingame) video_vblank_idle();
			if (pressed(KEY_UP)) { item = (item + NI - 1) % NI; break; }
			if (pressed(KEY_DOWN)) { item = (item + 1) % NI; break; }
			int d = pressed(KEY_RIGHT) ? 1 : pressed(KEY_LEFT) ? -1 : 0;
			if (pressed(KEY_A) && item != NI - 1) d = 1;
			if (d) {
				switch (item) {
				case 0: if (!ingame && choose_dir()) dir_changed = 1; break;
				case 1: cfg.display = (cfg.display + 3 + d) % 3; break;
				case 2: cfg.zoom += d; if (cfg.zoom < 50) cfg.zoom = 50; if (cfg.zoom > 100) cfg.zoom = 100; cfg.display = 2; break;
				case 3: cfg.offx += 4 * d; if (cfg.offx < 0) cfg.offx = 0; if (cfg.offx > 64) cfg.offx = 64; break;
				case 4: cfg.offy += 4 * d; if (cfg.offy < 0) cfg.offy = 0; if (cfg.offy > 48) cfg.offy = 48; break;
				case 5: cfg.swap ^= 1; if (ingame) apply_swap(1); break;
				case 6: cfg.frameskip = (cfg.frameskip + 3 + d) % 3; break;
				case 7: cfg.sound ^= 1; break;
				case 8: cfg.stats ^= 1; break;
				case 9: cfg.profile ^= 1; if (ingame && cfg.profile) prof_start(); break;
				}
				if (ingame && item >= 1 && item <= 4) { video_set_display(cfg_pct(), cfg.offx, cfg.offy); video_frame(); }
				break;
			}
			if (pressed(KEY_B) || (pressed(KEY_A) && item == NI - 1) || pressed(KEY_START)) { cfg_store(); return; }
		}
	}
}

/* --------------------------------------------------------------- game */
static const game_t *cur_game;
static const entry_t *cur_entry;
static uint32_t save_timer;

/* ---- saves: JKDSSAVE.SAV next to the .nds (header: settings + game ids, then 2 KB per game) */
#define SAV_NAME   "JKDSSAVESAV"
#define SAV_GAMES  200
#define SAV_HDR    4096
#define SAV_SIZE   (SAV_HDR + SAV_GAMES * 2048)
static uint8_t sav_hdr[SAV_HDR] __attribute__((aligned(32)));
static int sav_ready;
int cfg_swap_now(void) { return cfg.swap; }

static uint32_t save_slot_off(void)       /* old location inside the .nds */
{
	if (!arc_save || !cur_entry || !cur_entry->e) return 0;
	return arc_base + arc_save + 2048 * (uint32_t)(cur_entry->e - arc);
}
static int sav_find(const char *id, int create)
{
	for (int i = 0; i < SAV_GAMES; i++) {
		char *e = (char *)sav_hdr + 512 + 16 * i;
		if (!strncmp(e, id, 16)) return i;
		if (!e[0] || (uint8_t)e[0] == 0xff) {
			if (!create) return -1;
			memset(e, 0, 16); strncpy(e, id, 15);
			storage_sav_write(0, sav_hdr, SAV_HDR);
			return i;
		}
	}
	return -1;
}
/* settings: JKDS.CFG next to the .nds, plain text (key=value), fixed 2 KB */
#define CFG_SIZE 2048
static int cfg_file_ok;
static void cfg_store(void)
{
	static char t[CFG_SIZE] __attribute__((aligned(32)));
	memset(t, ' ', CFG_SIZE);
	int n = 0;
#define PUT(...) do { ui_fmt(t + n, CFG_SIZE - n, __VA_ARGS__); n += strlen(t + n); } while (0)
	PUT("; JAKKS TV Games DS settings\r\n");
	PUT("romdir=%s\r\n", rom_dir);
	PUT("display=%d\r\nzoom=%d\r\noffx=%d\r\noffy=%d\r\n", cfg.display, cfg.zoom, cfg.offx, cfg.offy);
	PUT("swap=%d\r\nframeskip=%d\r\nsound=%d\r\nstats=%d\r\nprofile=%d\r\n", cfg.swap, cfg.frameskip, cfg.sound, cfg.stats, cfg.profile);
#undef PUT
	t[n] = ' ';
	t[CFG_SIZE - 2] = '\r'; t[CFG_SIZE - 1] = '\n';
	int created;
	storage_file_select(2);
	if (storage_sav_open("JKDS    CFG", CFG_SIZE, &created)) cfg_file_ok = storage_sav_write(0, t, CFG_SIZE);
	storage_file_select(0);
}
static int cfg_num(const char *v) { int x = 0, neg = *v == '-'; if (neg) v++; while (*v >= '0' && *v <= '9') x = x * 10 + *v++ - '0'; return neg ? -x : x; }
static int cfg_load(void)
{
	static char t[CFG_SIZE + 1] __attribute__((aligned(32)));
	int created;
	storage_file_select(2);
	int ok = storage_sav_open("JKDS    CFG", CFG_SIZE, &created) && !created && storage_sav_read(0, t, CFG_SIZE);
	storage_file_select(0);
	if (!ok) return 0;
	t[CFG_SIZE] = 0;
	for (char *l = t; *l; ) {
		char *e = l; while (*e && *e != '\n' && *e != '\r') e++;
		char c = *e; *e = 0;
		char *eq = l; while (*eq && *eq != '=') eq++;
		if (*eq == '=' && l[0] != ';') {
			*eq = 0; const char *k = l, *v = eq + 1;
			if (!strcmp(k, "romdir")) { int i = 0; while (v[i] && i < 127) { rom_dir[i] = v[i]; i++; } while (i > 0 && rom_dir[i - 1] == ' ') i--; rom_dir[i] = 0; }
			else if (!strcmp(k, "display")) cfg.display = cfg_num(v);
			else if (!strcmp(k, "zoom")) cfg.zoom = cfg_num(v);
			else if (!strcmp(k, "offx")) cfg.offx = cfg_num(v);
			else if (!strcmp(k, "offy")) cfg.offy = cfg_num(v);
			else if (!strcmp(k, "swap")) cfg.swap = cfg_num(v);
			else if (!strcmp(k, "frameskip")) cfg.frameskip = cfg_num(v);
			else if (!strcmp(k, "sound")) cfg.sound = cfg_num(v);
			else if (!strcmp(k, "stats")) cfg.stats = cfg_num(v);
			else if (!strcmp(k, "profile")) cfg.profile = cfg_num(v);
		}
		*e = c; l = e; while (*l == '\n' || *l == '\r') l++;
	}
	cfg_check();
	return 1;
}
static void sav_init(void)
{
	int created = 0;
	if (!storage_sav_open(SAV_NAME, SAV_SIZE, &created)) return;
	if (created || !storage_sav_read(0, sav_hdr, SAV_HDR) || memcmp(sav_hdr, "JKDSSAV1", 8)) {
		memset(sav_hdr, 0, SAV_HDR);
		memcpy(sav_hdr, "JKDSSAV1", 8);
		memcpy(sav_hdr + 16, &cfg, sizeof(cfg));
		storage_sav_write(0, sav_hdr, SAV_HDR);
		sav_ready = 1;
		/* take over saves kept inside the .nds by older versions */
		static uint8_t buf[2048] __attribute__((aligned(32)));
		for (int i = 0; arc_save && i < arc_count; i++) {
			if (!storage_read(arc_base + arc_save + 2048 * i, buf, 2048)) break;
			int used = 0;
			for (int k = 0; k < 2048; k++) if (buf[k] != 0xff) { used = 1; break; }
			if (!used) continue;
			int slot = sav_find(arc[i].id, 1);
			if (slot >= 0) storage_sav_write(SAV_HDR + 2048 * slot, buf, 2048);
		}
		return;
	}
	sav_ready = 1;
	if (!cfg_file_ok) { memcpy(&cfg, sav_hdr + 16, sizeof(cfg)); cfg_check(); }   /* settings of v1.3-v1.6 */
}
static void save_load(void)
{
	memset(spgv.eep_data, 0xff, 2048);
	if (cur_game->eep) {
		int slot = sav_ready ? sav_find(cur_entry->g->id, 0) : -1;
		if (slot >= 0) storage_sav_read(SAV_HDR + 2048 * slot, spgv.eep_data, 2048);
		else if (!sav_ready) { uint32_t o = save_slot_off(); if (o) storage_read(o, spgv.eep_data, 2048); }
	}
	spg.eep.dirty = 0;
}
static void save_flush(void)
{
	if (!cur_game->eep || !spg.eep.dirty) return;
	static uint8_t buf[2048] __attribute__((aligned(32)));
	memcpy(buf, spgv.eep_data, 2048);
	if (sav_ready) {
		int slot = sav_find(cur_entry->g->id, 1);
		if (slot >= 0 && storage_sav_write(SAV_HDR + 2048 * slot, buf, 2048)) spg.eep.dirty = 0;
		return;
	}
	uint32_t o = save_slot_off();
	if (o && storage_can_write() && storage_write(o, buf, 2048)) spg.eep.dirty = 0;
}
static uint16_t *extram;

static void message(const char *a, const char *b)
{
	ui_clear(UI_BOT, C_BG);
	header(UI_BOT, "JAKKS TV Games", "v" VERSION);
	ui_text_c(UI_BOT, &font_title, 128, 70, a, C_WHITE);
	if (b) ui_wrap(UI_BOT, &font_body, 16, 94, 224, b, C_TEXT, 14, 3);
	ui_flush(UI_BOT);
}

static void progress(int pct)
{
	ui_rect(UI_BOT, 28, 140, 200, 8, C_LINE);
	ui_rect(UI_BOT, 28, 140, 2 * pct, 8, C_ACCENT);
	ui_flush_rows(UI_BOT, 140, 148);
}

static int load_game(const entry_t *en)
{
	const game_t *g = en->g;
	heap_ptr = heap_game;
	dsi_ptr = 0;
	uint32_t xram_bytes = (g->map == MAP_HMBB || g->map == MAP_MK) ? 0x40000 : 0;
	extram = 0;
	if (xram_bytes) { extram = (uint16_t *)halloc(xram_bytes); memset(extram, 0, xram_bytes); }
	/* load the whole compressed game if it leaves room for a decent page cache */
	uint32_t avail = HEAP_END - heap_ptr;
	/* inflating from RAM is ~20x cheaper than reading pages from the card: load the game whenever a small cache remains */
	const uint32_t min_cache = FORCE_STREAM ? 0x7fffffff : 256 * 1024;
	uint8_t *blob = 0;
	/* the whole ROM decompressed in RAM if it fits (most 1-2 MB games): nothing is unpacked while playing */
	uint32_t ahdr[4] __attribute__((aligned(4)));
	int full = 0;
	raw_file_words = 0;
	if (!en->e) {
		/* ROM image file from the ROM folder */
		if (!storage_rom_open(en->fclus, en->fsize)) { message("Read error!", "Cannot open the ROM file."); return 0; }
		raw_file_words = en->fsize / 2;
		uint32_t need = ((en->fsize + 4095) & ~4095u) + 4096;
		uint32_t *jbuf = 0, jsz = 0;
		uint8_t *a2 = dsi_alloc(need + 2 * 1024 * 1024);                 /* DSi: the RAM above the first 4 MB */
		if (a2) {
			romcache_init(a2, need);
			jbuf = (uint32_t *)(a2 + need); jsz = 2 * 1024 * 1024;
			full = 1;
		} else if (need + JIT_CODE_MIN + 128 <= avail) {
			uint8_t *cache = halloc(need);
			romcache_init(cache, need);
			uint32_t rest = HEAP_END - heap_ptr - 128;
			jsz = rest >= JIT_CODE_MAX ? JIT_CODE_MAX : rest & ~4095u;
			jbuf = (uint32_t *)halloc(jsz);
			full = 1;
		}
		if (full) {
			romcache_set_game(g, 0, 0, en->fsize, extram);
			message("Loading...", g->title);
			if (!romcache_preload((uint8_t *)jbuf, jsz & ~511u, progress)) { message("Read error!", "Press B"); return 0; }
			jit_set_buffer(jbuf, jsz);
		} else {
			/* bigger than the free RAM (4/8 MB games on a DS): pages are read from the card when needed */
			uint32_t rest = HEAP_END - heap_ptr - 128;
			jsz = JIT_CODE_MIN;
			while (jsz < JIT_CODE_MAX && rest >= jsz + 256 * 1024 + 1024 * 1024) jsz += 256 * 1024;
			jit_set_buffer((uint32_t *)halloc(jsz), jsz);
			uint32_t cache_len = HEAP_END - heap_ptr - 64;
			uint8_t *cache = halloc(cache_len);
			romcache_init(cache, cache_len);
			romcache_set_game(g, 0, 0, en->fsize, extram);
			full = 1;
		}
	}
	if (!full && dsi_mode && storage_read(arc_base + en->e->off, ahdr, 16) && ahdr[1] && ahdr[1] <= 2048) {
		/* DSi mode: 16 MB RAM, everything fits above the first 4 MB */
		uint32_t need = (ahdr[1] * 4096 + 4096 + 4095) & ~4095u;
		uint8_t *a2 = dsi_alloc(need + 2 * 1024 * 1024);
		if (!a2) a2 = halloc(need + 2 * 1024 * 1024);
		if (!a2) { message("Out of memory", "Press B"); return 0; }
		romcache_init(a2, need);
		uint32_t *jbuf = (uint32_t *)(a2 + need);
		uint32_t jsz = 2 * 1024 * 1024;
		romcache_set_game(g, 0, arc_base + en->e->off, en->e->len, extram);
		message("Loading...", g->title);
		if (!romcache_preload((uint8_t *)jbuf, jsz, progress)) { message("Read error!", "Press B"); return 0; }
		jit_set_buffer(jbuf, jsz);
		full = 1;
	}
	if (!full && !FORCE_STREAM && storage_read(arc_base + en->e->off, ahdr, 16)) {
		uint32_t need = ahdr[1] * 4096 + 4096;
		if (ahdr[1] && ahdr[1] <= 2048 && need + JIT_CODE_MIN + 128 <= avail) {
			full = 1;
			uint8_t *cache = halloc(need);
			romcache_init(cache, need);
			uint32_t rest = HEAP_END - heap_ptr - 128;
			uint32_t jsz = rest >= JIT_CODE_MAX ? JIT_CODE_MAX : rest & ~4095u;
			uint32_t *jbuf = (uint32_t *)halloc(jsz);
			romcache_set_game(g, 0, arc_base + en->e->off, en->e->len, extram);
			message("Loading...", g->title);
			/* the (still unused) JIT buffer is the read buffer */
			if (!romcache_preload((uint8_t *)jbuf, jsz & ~511u, progress)) { message("Read error!", "Press B"); return 0; }
			jit_set_buffer(jbuf, jsz);
		}
	}
	if (full) ;
	else if (en->e->len + min_cache + JIT_CODE_MIN <= avail) {
		blob = halloc(en->e->len);
		message("Loading...", g->title);
		uint32_t chunk = 64 * 1024;
		for (uint32_t o = 0; o < en->e->len; o += chunk) {
			uint32_t n = en->e->len - o < chunk ? en->e->len - o : chunk;
			if (!storage_read(arc_base + en->e->off + o, blob + o, n)) { message("Read error!", "Press B"); return 0; }
			progress((o + n) * 100 / en->e->len);
		}
		dc_flush_all();
	}
	if (!full) {
		/* code buffer: grow it while the page cache keeps at least 1 MB (or what it would have had) */
		uint32_t rest = HEAP_END - heap_ptr - 128;
		uint32_t jsz = JIT_CODE_MIN;
		while (jsz < JIT_CODE_MAX && rest >= jsz + 256 * 1024 + 1024 * 1024) jsz += 256 * 1024;
		jit_set_buffer((uint32_t *)halloc(jsz), jsz);
		uint32_t cache_len = HEAP_END - heap_ptr - 64;
		uint8_t *cache = halloc(cache_len);
		romcache_init(cache, cache_len);
		romcache_set_game(g, blob, arc_base + en->e->off, en->e->len, extram);
	}


	cur_game = g;
	cur_entry = en;
	audio_reset();
	spg_init(0, 0x400000);
	spg_set_game(g);
	save_load();
	save_timer = 0;
	jit_flush();
	spg_reset();
	video_reset();
	video_set_display(cfg_pct(), cfg.offx, cfg.offy);
	IPC->miss_rd = IPC->miss_wr;
	IPC->arm7_misses = 0;
	IPC->mute = 0; IPC->sound_off = !cfg.sound;
	return 1;
}

#define STATS_Y 118
static void draw_ingame_ui(void)
{
	ui_clear(UI_BOT, C_BG);
	header(UI_BOT, cur_game->title, 0);
	const inmap_t *m = cur_game->in;
	ui_text(UI_BOT, &font_small, 10, 26, "CONTROLS", C_DIM, 0);
	struct { const char *k, *v; } rows[9]; int n = 0;
	if (cur_game->in_portc) {
		/* TV Touch: the touchpad (see game_tvt_input) */
		int edges = !strcmp(cur_game->id, "tvtchspd");
		rows[n].k = "D-Pad"; rows[n++].v = edges ? "touch pad edge" : "slide finger";
		rows[n].k = edges ? "A/X" : "A/B"; rows[n++].v = "pad button";
		if (edges) { rows[n].k = "B"; rows[n++].v = "tap (jump)"; rows[n].k = "Y"; rows[n++].v = "double tap"; }
		rows[n].k = "START"; rows[n++].v = "corner tap";
	} else {
		if (m->up || cur_game->adc) { rows[n].k = "D-Pad"; rows[n++].v = cur_game->adc ? "move (analog)" : "move"; }
		if (m->a) { rows[n].k = m->x ? "A" : "A/X"; rows[n++].v = "button A"; }
		if (m->b) { rows[n].k = m->y ? "B" : "B/Y"; rows[n++].v = "button B"; }
		if (m->x) { rows[n].k = "X"; rows[n++].v = "button C"; }
		if (m->y) { rows[n].k = "Y"; rows[n++].v = "button D"; }
		if (m->l || m->r) { rows[n].k = "L/R"; rows[n++].v = "block"; }
		if (m->start) { rows[n].k = "START"; rows[n++].v = "pause"; }
	}
	int bw = 0;
	for (int i = 0; i < n; i++) { int w = ui_badgew(rows[i].k); if (w > bw) bw = w; }
	int two = cfg.stats && n > 4;          /* compact two-column layout above the statistics */
	for (int i = 0; i < n; i++) {
		int col = two ? i & 1 : 0, row = two ? i >> 1 : i;
		int x = 10 + col * 124, y = 40 + row * 17;
		if (y > (cfg.stats ? STATS_Y - 20 : 156)) break;
		ui_badge(UI_BOT, x + (bw - ui_badgew(rows[i].k)) / 2, y, rows[i].k, C_LINE);
		ui_text(UI_BOT, &font_body, x + bw + 8, y, rows[i].v, C_TEXT, two ? 116 - bw - 8 : 230 - bw);
	}
	if (cfg.stats) {
		ui_rect(UI_BOT, 0, STATS_Y - 4, 256, 1, C_LINE);
		ui_text(UI_BOT, &font_small, 10, STATS_Y, "PERFORMANCE", C_DIM, 0);
	}
	footer(UI_BOT, 175, "SELECT\0Emulator menu\0");
	ui_text_r(UI_BOT, &font_small, 250, 179, "v" VERSION, C_DARK);
	ui_flush(UI_BOT);
}

static void draw_stats(uint32_t fps, uint32_t emu, uint32_t cpu, uint32_t vid, uint32_t nskip)
{
	ui_rect(UI_BOT, 0, STATS_Y + 12, 256, 42, C_BG);
	int y = STATS_Y + 13;
	ui_printf(UI_BOT, &font_title, 10, y, fps >= 55 ? C_GREEN : fps >= 30 ? C_GOLD : C_RED, "%d", fps);
	ui_text(UI_BOT, &font_small, 36, y + 4, "fps", C_DIM, 0);
	ui_printf(UI_BOT, &font_small, 70, y, C_TEXT, "frame %d.%d ms  (%d%%)", emu / 1000, emu / 100 % 10, 16667 * 100 / (emu ? emu : 1));
	ui_printf(UI_BOT, &font_small, 70, y + 11, C_TEXT, "cpu %d.%d   video %d.%d ms", cpu / 1000, cpu / 100 % 10, vid / 1000, vid / 100 % 10);
	ui_printf(UI_BOT, &font_small, 10, y + 24, C_DIM, "%s %dMHz  jit %dKB  snd %d%% ur %d  skip %d",
		dsi_mode ? "DSi" : "DS", cpu133 ? 133 : 67, jit_stats.code_bytes >> 10, IPC->arm7_load / 10, IPC->underruns, nskip);
	ui_flush_rows(UI_BOT, STATS_Y + 12, STATS_Y + 54);
}

/* returns 0 = resume, 1 = quit to list */
static int pause_menu(void)
{
	IPC->mute = 1;
	int item = 0;
	const char *items[4] = { "Resume", "Reset game", "Settings", "Quit to game list" };
	for (;;) {
		ui_clear(UI_BOT, C_BG);
		header(UI_BOT, "Paused", 0);
		ui_text(UI_BOT, &font_small, 10, 28, cur_game->title, C_DIM, 236);
		for (int i = 0; i < 4; i++) {
			int y = 46 + i * 22, on = i == item;
			if (on) ui_rect(UI_BOT, 0, y, 256, 20, C_SEL);
			ui_text(UI_BOT, on ? &font_bold : &font_body, 16, y + 3, items[i], on ? C_WHITE : C_TEXT, 0);
		}
		footer(UI_BOT, 175, "A\0Select\0B\0Resume\0");
		ui_flush(UI_BOT);
		for (;;) {
			wait_vblank(); poll_keys();
			video_vblank_idle();
			if (pressed(KEY_UP)) { item = (item + 3) % 4; break; }
			if (pressed(KEY_DOWN)) { item = (item + 1) % 4; break; }
			if (pressed(KEY_B) || pressed(KEY_SELECT)) { item = 0; goto chosen; }
			if (pressed(KEY_A)) goto chosen;
		}
	}
chosen:
	if (item == 2) { settings_menu(1); return pause_menu(); }
	if (item == 1) {
		audio_reset();
		jit_flush();
		spg_reset();
		video_reset();
		video_set_display(cfg_pct(), cfg.offx, cfg.offy);
	}
	if (item == 3) { audio_reset(); save_flush(); return 1; }
	IPC->mute = 0; IPC->sound_off = !cfg.sound;
	draw_ingame_ui();
	return 0;
}

/* ---- profiler: timer 2 samples the interrupted pc (4 kHz); written to JKDSPROF.BIN for analysis */
static uint32_t prof_itcm[2048];               /* ITCM, 16 byte buckets */

static uint32_t prof_total, prof_other, prof_frames;
void prof_sample(uint32_t pc)
{
	prof_total++;
	if (pc - 0x01FF8000u < 0x8000u) prof_itcm[(pc - 0x01FF8000u) >> 4]++;
	else if (pc - 0x02000000u < 0x01000000u) prof_main[(pc - 0x02000000u) >> 10]++;
	else prof_other++;
}
static void prof_start(void)
{
	if (prof_running) return;
	prof_running = 1;
	memset(prof_itcm, 0, sizeof(prof_itcm)); memset(prof_main, 0, sizeof(prof_main));
	prof_total = prof_other = prof_frames = 0;
	TM2CNT_H = 0; TM2CNT_L = (uint16_t)(65536 - 8378); TM2CNT_H = 0xC0;
	IE |= 1u << 5;
}
static void prof_stop(void) { IE &= ~(1u << 5); TM2CNT_H = 0; prof_running = 0; }
#define PROF_JIT_MAX (2u << 20)
#define PROF_SIZE (4096 + 8192 + 0x10000 + PROF_JIT_MAX + 0x10000)
static void prof_write(void)
{
	if (!prof_total) {
		message("Profiler: no samples", "The measuring timer did not run. Press A.");
		for (;;) { wait_vblank(); poll_keys(); if (pressed(KEY_A) || pressed(KEY_B)) break; }
		return;
	}
	message("Writing JKDSPROF.BIN...", "Profile for the developer. Send this file (and the game name).");
	int created;
	storage_file_select(1);
	int ok = storage_sav_open("JKDSPROFBIN", PROF_SIZE, &created);
	if (ok) {
		static uint32_t h[1024] __attribute__((aligned(32)));
		memset(h, 0, sizeof(h));
		memcpy(h, "JKDSPRF1", 8);
		memcpy(&h[2], VERSION, sizeof(VERSION) < 8 ? sizeof(VERSION) : 8);
		h[3] = 10;                                   /* main RAM bucket size: 1 << 10 */
		h[4] = prof_total; h[5] = prof_other; h[6] = prof_frames;
		h[7] = (uint32_t)jit_cfg.code_host; h[8] = jit_cfg.code_size; h[9] = (uint32_t)jit_htab_host(); h[10] = jit_htab_size();
		h[11] = dsi_mode; h[12] = cpu133; h[13] = cfg.sound; h[14] = cfg.frameskip; h[15] = cfg_pct();
		for (int i = 0; i < 16; i++) h[16 + i] = bench[i];
		h[32] = jit_stats.code_bytes; h[33] = jit_stats.cold_bytes; h[34] = jit_stats.flushes; h[35] = rc_stats.major;
		if (cur_entry) strncpy((char *)&h[40], cur_entry->g->id, 16);
		uint32_t o = 0;
		ok = storage_sav_write(o, h, 4096); o += 4096;
		ok = ok && storage_sav_write(o, prof_itcm, 8192); o += 8192;
		ok = ok && storage_sav_write(o, prof_main, 0x10000); o += 0x10000;
		uint32_t js = jit_cfg.code_size < PROF_JIT_MAX ? jit_cfg.code_size & ~511u : PROF_JIT_MAX;
		ok = ok && storage_sav_write(o, jit_cfg.code_host, js); o += PROF_JIT_MAX;
		uint32_t hs = jit_htab_size() < 0x10000 ? jit_htab_size() : 0x10000;
		ok = ok && storage_sav_write(o, jit_htab_host(), hs & ~511u);
	}
	storage_file_select(0);
	message(ok ? "Profile written" : "Could not write the profile", ok ? "JKDSPROF.BIN is next to the .nds file. Press A." : "Press A.");
	for (;;) { wait_vblank(); poll_keys(); if (pressed(KEY_A) || pressed(KEY_B)) break; }
}

/* benchmark record (read from RAM dumps by the test harness) */
uint32_t bench[16] = { 0xBE4C0001 };
static void run_game(void)
{
	bench[6] = 999; bench[7] = bench[8] = bench[9] = bench[10] = bench[11] = 0;
	spg_hook_vblank = video_frame_timed;
	spg_hook_batch = service_arm7_poll;
	apply_swap(1);
	if (cfg.profile) prof_start();
	draw_ingame_ui();
	uint32_t acc = 0, accn = 0, nskip = 0, skipped = 0, shown = 0, fps_t = timer_read();
	/* pacing: emulated frames vs. DS vblanks (PAL: 6 vblanks per 5 frames) */
	const int32_t A = cur_game->pal ? 5 : 1, B = cur_game->pal ? 6 : 1;
	uint32_t base = vbl_count, nfr = 0;
	irq_present = 1;
	for (;;) {
		poll_keys();
		if (pressed(KEY_SELECT)) {
			while (frame_pending) ;
			irq_present = 0;
			int quit = pause_menu();
			irq_present = 1;
			if (quit) { irq_present = 0; while (frame_pending) video_vblank_idle(); apply_swap(0); int pr = prof_running; prof_stop(); if (pr || cfg.profile) prof_write(); return; }
			base = vbl_count; nfr = 0;
		}
		uint32_t k = keys_now;
		if (cur_game->in_portc) game_tvt_input(cur_game, k, 0, 0, 0);   /* TV Touch: the pad from the D-pad */
		spg.input = game_map_input(cur_game, k);
		if (cur_game->adc) game_map_adc(cur_game, k, spg.adc);

		/* sample pages the mixer asked for (it wakes us with an IPC interrupt) */
		romcache_service_arm7();
		/* ahead of real time: sleep until the next vblank */
		int32_t lag = (int32_t)(vbl_count - base) * A - (int32_t)nfr * B;
		if (lag < 0) { cpu_halt(); continue; }
		/* more than 3 frames behind: accept the slowdown instead of chasing it (avoids endless skipping) */
		if (lag > 3 * B) { base = vbl_count; nfr = 0; lag = 0; }
		/* skip drawing at most every other frame, so the picture never drops below half rate */
		/* Auto: draw at least every other frame; Max: at least every 4th */
		int skip = cfg.frameskip && lag >= 2 * B && skipped < (cfg.frameskip == 2 ? 3u : 1u);
		video_skip = skip;

		/* write EEPROM changes back to the card a few seconds after the game stops writing */
		if (spg.eep.dirty) {
			if (++save_timer > 180 && spg.eep.state == 0) {
				while (frame_pending) ;
				IPC->mute = 1; save_flush(); IPC->mute = 0; IPC->sound_off = !cfg.sound; save_timer = 0; base = vbl_count; nfr = 0;
			}
		} else save_timer = 0;
		uint32_t t0 = timer_read();
		spg_run_frame();
		uint32_t t1 = timer_read();
		acc += t1 - t0; accn++;
		bench[10]++; bench[11] += (t1 - t0) / 34; bench[12] = jit_stats.flushes; bench[13] = jit_stats.code_bytes; bench[14] = jit_stats.cold_bytes; bench[15] = IPC->arm7_misses;
		nfr++; prof_frames++;
		if (skip) { skipped++; nskip++; } else { skipped = 0; shown++; }

		if ((t1 - fps_t) >= 33513982u) {
			{
				uint32_t n = accn ? accn : 1;
				bench[1] = shown; bench[2] = (acc - prof_t_wait) / n / 34; bench[3] = (acc - prof_t_video - prof_t_wait) / n / 34;
				bench[4] = prof_t_video / n / 34; bench[5] = IPC->arm7_load / 10;
				if (++bench[8] > 3) { bench[7] += shown; bench[9]++; if (shown < bench[6]) bench[6] = shown; }
			}
			if (cfg.stats) draw_stats(shown, bench[2], bench[3], bench[4], nskip);
			shown = 0; fps_t = t1; nskip = 0;
			prof_t_video = prof_t_vbl = prof_t_cpu = prof_ops = prof_t_wait = 0;
			acc = accn = 0;
		}
	}
}

static void fatal(const char *a, const char *b)
{
	message(a, b);
	for (;;) ;
}

/* DSi / 3DS in DSi mode: 16 MB of RAM (no 4 MB mirror) and an ARM9 that can run at 133 MHz */
static void detect_dsi(void)
{
	volatile uint32_t *a = (volatile uint32_t *)0x023EF800;     /* uncached (MPU region 7, end of the shared block) */
	volatile uint32_t *b = (volatile uint32_t *)0x027EF800;     /* 4 MB higher: a mirror on a DS */
	extern void dc_flush_range(const void *p, uint32_t len);
	uint32_t keep = *a, r1, r2;
	*a = 0x5A5A1234; dc_flush_range((const void *)b, 32); r1 = *b;
	*a = 0xA5A5EDCB; dc_flush_range((const void *)b, 32); r2 = *b;
	*a = keep;
	dsi_mode = !(r1 == 0x5A5A1234 && r2 == 0xA5A5EDCB);
	if (dsi_mode && (SCFG_EXT & 0x80000000u)) {
		SCFG_CLK |= 1;
		for (volatile int i = 0; i < 64; i++) ;
		cpu133 = SCFG_CLK & 1;
	}
}

/* ------------------------------------------------------------------ exit to the launcher
 * The same way libnds' exit() does it (PicoDriveTWL and every other libnds/BlocksDS program):
 * - the launcher left a bootstub (signature 'bootstub' at 0x02FF4000; DS mirror 0x027F4000, DSi 0x0CFF4000):
 *   switch off MPU, caches and TCMs and run its ARM9 reboot code. It loads the launcher again; our ARM7
 *   takes part through the IPC FIFO handshake (see main7.c).
 * - no bootstub: the ARM7 reboots the console (DSi / 3DS: back to the system's launcher) or switches a DS off. */
static int confirm_exit(void)
{
	message("Exit to the launcher?", "A = yes, B = no. Settings and saves are kept.");
	footer(UI_BOT, 175, "A\0Yes\0B\0No\0");
	ui_flush(UI_BOT);
	for (;;) {
		wait_vblank(); poll_keys();
		if (pressed(KEY_A)) return 1;
		if (pressed(KEY_B)) return 0;
	}
}

static void exit_to_launcher(void)
{
	extern void dc_flush_all(void);
	IPC->mute = 1;
	audio_reset();
	save_flush();
	volatile uint32_t *bs = (volatile uint32_t *)(dsi_mode ? 0x0CFF4000 : 0x027F4000);
	int stub = bs[0] == 0x746F6F62u && bs[1] == 0x62757473u;      /* "bootstub" */
	message("Bye!", stub ? "Back to the launcher..." : dsi_mode ? "Restarting the console..." : "Switching off...");
	for (int i = 0; i < 20; i++) wait_vblank();      /* let the last card writes finish */
	if (stub) {
		uint32_t a9 = bs[2];
		if (a9 < 0x02000000u) a9 += 0x02FF4000u;                   /* stored as an offset by some stubs */
		if (dsi_mode && (SCFG_EXT & 0x80000000u)) SCFG_EXT |= (1u << 14) | (1u << 15);   /* RAM back to 32 MB (libnds) */
		dc_flush_all();
		__asm__ volatile(
			"mov	r1, %0\n\t"                       /* target in r1 (not banked between modes) */
			"mov	r0, #0x04000000\n\t"
			"str	r0, [r0, #0x208]\n\t"          /* IME = 0 */
			"mrc	p15, 0, r0, c1, c0, 0\n\t"
			"bic	r0, r0, #0x00050000\n\t"         /* DTCM and ITCM off */
			"bic	r0, r0, #0x00001000\n\t"         /* I-cache off */
			"bic	r0, r0, #0x00000005\n\t"         /* D-cache and MPU off */
			"mcr	p15, 0, r0, c1, c0, 0\n\t"
			"mov	r0, #0\n\t"
			"mcr	p15, 0, r0, c7, c5, 0\n\t"     /* invalidate I-cache */
			"mcr	p15, 0, r0, c7, c10, 4\n\t"    /* drain write buffer */
			"ldr	r2, =0x02FF4000\n\t"           /* stacks below the bootstub (libnds) */
			"msr	cpsr_c, #0xD2\n\t" "mov	sp, r2\n\t"
			"sub	r2, r2, #0x100\n\t"
			"msr	cpsr_c, #0xD3\n\t" "mov	sp, r2\n\t"
			"msr	cpsr_c, #0xDF\n\t" "sub	sp, r2, #0x100\n\t"
			"bx	r1\n\t"
			".ltorg"
			:: "r"(a9) : "r0", "r1", "r2", "memory");
	}
	IPC->exit_req = dsi_mode ? 2 : 1;
	for (;;) wait_vblank();
}

#ifdef BOOT_DIAG
/* boot checkpoints: the backdrop colour of both screens shows how far start-up got */
static void ck(uint16_t c)
{
	*(volatile uint32_t *)0x04000000 = 0x00010000;   /* display on, backdrop only */
	*(volatile uint32_t *)0x04001000 = 0x00010000;
	*(volatile uint16_t *)0x05000000 = c;
	*(volatile uint16_t *)0x05000400 = c;
	for (volatile int i = 0; i < 3000000; i++) ;
}
#define CK(c) ck(c)
#else
#define CK(c) ((void)0)
#endif

int main(void)
{
	POWCNT1 = 0x820F;
	CK(0x001F);                                   /* red: ARM9 reached main */
	/* main memory bus: ARM7 priority (bit 15 = 1), so the sound mixer's sample reads are never starved */
	*(volatile uint16_t *)0x04000204 |= 1u << 15;
	detect_dsi();
	CK(0x03E0);                                   /* green: mode detected */
	ui_init();
	CK(0x7C00);                                   /* blue: UI up */
	memset((void *)IPC, 0, sizeof(ipc_t));
	IPC->volume = 127;
	IPC->keys_ext = 0xffff;
	IPC->mute = 1;
	heap_ptr = __heap_start;

	if ((uint32_t)&cpu != 0x0B000000) fatal("FATAL: cpu struct misplaced", 0);
	spg_init(0, 0x400000);
	jit_setup((uint32_t *)(HEAP_END - JIT_CODE_MIN), JIT_CODE_MIN);   /* placeholder until a game is loaded */
	video_init();
	CK(0x03FF);                                   /* yellow: video up */
	IPCFIFOCNT = 0x8000 | 0x4000 | 0x0008;   /* IPC FIFO on, as in libnds (the launcher's bootstub uses it to reset the ARM7) */
	IPC->arm7_cmd = IPC_MAGIC;
	timer_start();
	irq_init();
	CK(0x7C1F);                                   /* magenta: IRQs on */

	message("Looking for the game archive...", 0);
	if (!storage_init(halloc)) {
		message("Storage error", "Cannot access the SD card. Use a flashcart with DLDI support, or start it from the SD card of a DSi / 3DS in DSi mode.");
		ui_printf(UI_BOT, &font_small, 16, 150, C_RED, "fat: %s", storage_info.err);
		ui_flush(UI_BOT);
		for (;;) ;
	}
	CK(0x7FE0);                                   /* cyan: SD card OK */
	archive_open();                      /* games appended to the .nds (optional) */
	cfg_load();
	sav_init();
	if (!cfg_file_ok) cfg_store();       /* create JKDS.CFG */
	message("Scanning the ROM folder...", rom_dir[0] ? rom_dir : "(folder of the .nds)");
	scan_roms();
	build_list();
	heap_game = heap_ptr;
	CK(0x7FFF);                                   /* white: ROM scan done */

	sel = 0;
	for (;;) {
		if (dir_changed) {
			dir_changed = 0;
			heap_ptr = heap_game;
			message("Scanning the ROM folder...", rom_dir[0] ? rom_dir : "(folder of the .nds)");
			scan_roms();
			build_list();
			sel = 0;
		}
		if (!nlist) {
			/* nothing found: explain, and let the user pick the folder */
			top_menu_screen(0);
			ui_clear(UI_BOT, C_BG);
			header(UI_BOT, "JAKKS TV Games", "v" VERSION);
			ui_text_c(UI_BOT, &font_title, 128, 30, "No games found", C_GOLD);
			static char t[300];
			ui_fmt(t, sizeof t, "Put your ROM files (MAME images such as jakkswwe.bin, unzipped) into a folder on the card and choose it in the settings. Folder now: %s", rom_dir[0] ? rom_dir : "folder of the .nds");
			ui_wrap(UI_BOT, &font_body, 14, 54, 228, t, C_TEXT, 13, 7);
			footer(UI_BOT, 175, "X\0Settings\0Y\0Credits\0START\0Exit\0");
			ui_flush(UI_BOT);
			int cr = 0;
			for (;;) { wait_vblank(); poll_keys(); if (pressed(KEY_X)) break; if (pressed(KEY_Y)) { cr = 1; break; } if (pressed(KEY_START)) { cr = 2; break; } }
			if (cr == 2) { if (confirm_exit()) exit_to_launcher(); continue; }
			if (cr) credits(); else settings_menu(0);
			continue;
		}
		top_menu_screen(&list[sel]);
		draw_list();
		int redraw = 0;
		for (;;) {
			wait_vblank(); poll_keys();
			int old = sel;
			if (pressed(KEY_UP)) sel = (sel + nlist - 1) % nlist;
			if (pressed(KEY_DOWN)) sel = (sel + 1) % nlist;
			if (pressed(KEY_LEFT) || pressed(KEY_L)) { sel -= LIST_ROWS; if (sel < 0) sel = 0; }
			if (pressed(KEY_RIGHT) || pressed(KEY_R)) { sel += LIST_ROWS; if (sel >= nlist) sel = nlist - 1; }
			if (sel != old) { redraw = 1; break; }
			if (pressed(KEY_X)) { settings_menu(0); redraw = 1; break; }
			if (pressed(KEY_Y)) { credits(); redraw = 1; break; }
			if (pressed(KEY_START)) { if (confirm_exit()) exit_to_launcher(); redraw = 1; break; }
			if (pressed(KEY_A)) {
				if (load_game(&list[sel])) run_game();
				redraw = 1; break;
			}
		}
		(void)redraw;
	}
}
