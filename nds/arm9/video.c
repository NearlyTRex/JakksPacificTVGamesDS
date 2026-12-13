// license:GPL-2.0+
// copyright-holders:Team Europe
/*
 * SPG2xx PPU -> Nintendo DS display hardware
 *
 *  - SPG tile layers (page 1/2) are rendered incrementally into two 8bpp
 *    512x256 extended-rotation bitmaps (BG3/BG2, VRAM A/B) and scaled to
 *    256x192 (factor 0.8) by the affine hardware.  Only changed tiles are
 *    redrawn; palette changes are free because the bitmaps hold indices.
 *  - SPG sprites are drawn as textured quads with the 3D engine (BG0), which
 *    lifts the 128 OBJ limit, scales for free and supports per-sprite alpha.
 *    Converted sprite graphics are cached in texture VRAM (C+D, 256KB).
 */
#include <stdint.h>
#include <string.h>
#include "../common/regs.h"
#include "../../core/spg.h"
#include "video.h"
extern uint32_t timer_read(void);
#ifdef PC_FAKE_HW
#include <stdlib.h>
#include <stdio.h>
#endif

video_stats_t vstats;
#ifdef PC_FAKE_HW
#define VSTAT_INC(x) (vstats.x++)
#else
#define VSTAT_INC(x) ((void)0)
#endif
uint32_t vdbg[4];

/* ---------------------------------------------------------------- palette */

static uint16_t ds_pal[256];          /* SPG palette converted to DS BGR555 */
static uint32_t transp_mask[8], last_transp_mask[8];

static inline uint16_t conv_col(uint16_t c)
{
	return ((c >> 10) & 0x1f) | (c & 0x03e0) | ((c & 0x1f) << 10);
}

static void update_palette(void)
{
	const uint16_t *p = &spgv.vram[0x300];
	for (int i = 0; i < 8; i++) transp_mask[i] = 0;
	for (int i = 0; i < 256; i++) {
		uint16_t c = p[i];
		ds_pal[i] = conv_col(c);
		if (c & 0x8000) transp_mask[i >> 5] |= 1u << (i & 31);
	}
}

static inline int is_transp(uint32_t idx) { return (transp_mask[(idx >> 5) & 7] >> (idx & 31)) & 1; }

/* SPG allows palette index 0 to be opaque, the DS treats it as transparent.
 * Opaque index-0 pixels are redirected to a palette slot that is transparent
 * in the SPG palette (and thus otherwise unused), holding the index-0 colour. */
static uint32_t bg_remap0, last_bg_remap0;
static uint32_t bg_alias, bg_alias_to, last_bg_alias;   /* slot bg_alias drawn with slot bg_alias_to (same colour) */
static uint16_t tex_pal[256] __attribute__((aligned(32)));
static void compute_bg_remap(void)
{
	bg_remap0 = 0; bg_alias = bg_alias_to = 0;
	if (is_transp(0)) return;
	for (int i = 255; i > 0; i--) if (is_transp(i)) { bg_remap0 = i; return; }
	/* no transparent slot: use a slot holding the same colour as index 0 */
	const uint16_t *p = &spgv.vram[0x300];
	for (int i = 255; i > 0; i--) if (p[i] == p[0]) { bg_remap0 = i; return; }
	/* else free a slot whose colour another slot has too: draw it with that one */
	static uint8_t seen[256], seen_n;
	static uint16_t seen_c[256];
	seen_n = 0; (void)seen;
	for (int i = 1; i < 256; i++) {
		for (int k = 0; k < seen_n; k++)
			if (seen_c[k] == p[i]) { bg_alias = i; bg_alias_to = seen[k]; bg_remap0 = i; return; }
		if (seen_n < 255) { seen_c[seen_n] = p[i]; seen[seen_n++] = i; }
	}
}
static uint32_t tex_remap(uint32_t po, uint32_t n)
{
	if (is_transp(po)) return 0;
	for (uint32_t j = n - 1; j > 0; j--)
		if (is_transp((po + j) & 0xff)) { tex_pal[(po + j) & 0xff] = ds_pal[po]; return j; }
	return 0;
}

/* ------------------------------------------------------------- tile layers */

#define CELLS_MAX 2048
typedef struct {
	uint32_t cell[CELLS_MAX];         /* last drawn key per map cell */
	uint32_t cfg;                     /* layer configuration key */
	uint32_t tmap, amap;
	int invalid;
	uint32_t used[64];
	uint32_t seg;
	volatile uint16_t *bmp;           /* 512x256 8bpp bitmap in VRAM */
	/* cells whose new content was not drawn yet because they were off screen */
	uint32_t stale[CELLS_MAX / 32];
	uint32_t nstale;
	/* geometry of the last update */
	int tw, th, ncx, ncy;
	uint32_t nc, gfx, attr;
} layer_t;

static layer_t layers[2];

static void layer_invalidate(layer_t *L)
{
	L->invalid = 1;
}

/* visible part of the 512x256 layer (screen-space window) */
static int vis_x0, vis_y0, vis_w, vis_h;
/* per-layer visibility of cell columns/rows for the current frame (rebuilt in update_layer) */
static uint64_t vis_cols;      /* bit cx: column intersects the visible window */
static uint64_t vis_rows;
static void build_vis_masks(const layer_t *L)
{
	vis_cols = vis_rows = 0;
	for (int cx = 0; cx < L->ncx; cx++) {
		uint32_t dx = (uint32_t)(cx * L->tw - vis_x0) & 511;
		if (dx < (uint32_t)vis_w || dx > (uint32_t)(512 - L->tw)) vis_cols |= 1ull << cx;
	}
	for (int cy = 0; cy < L->ncy; cy++) {
		uint32_t dy = (uint32_t)(cy * L->th - vis_y0) & 255;
		if (dy < (uint32_t)vis_h || dy > (uint32_t)(256 - L->th)) vis_rows |= 1ull << cy;
	}
}
static inline int cell_visible_fast(int cx, int cy) { return (vis_cols >> cx) & (vis_rows >> cy) & 1; }
static inline int cell_visible(const layer_t *L, int cx, int cy)
{
	uint32_t dx = (uint32_t)(cx * L->tw - vis_x0) & 511, dy = (uint32_t)(cy * L->th - vis_y0) & 255;
	return (dx < (uint32_t)vis_w || dx > (uint32_t)(512 - L->tw)) && (dy < (uint32_t)vis_h || dy > (uint32_t)(256 - L->th));
}

/* direct pointer to n graphics words at word address m (or 0 if not contiguous) */
#ifdef PC_FAKE_HW
static inline const uint16_t *gfx_ptr(uint32_t m, uint32_t n)
{
	if (m < 0x2800) return m + n <= 0x2800 ? &spgm.ram[m] : 0;
	if (m < 0x4000) return 0;
	return spg.rom + m;
}
#else
#include "romcache.h"
static inline const uint16_t *gfx_ptr(uint32_t m, uint32_t n)
{
	if (m < 0x2800) return m + n <= 0x2800 ? &spgm.ram[m] : 0;
	if (m < 0x4000) return 0;
	if ((m & 2047) + n > 2048) return 0;
	return rom_page_ptr(m >> 11) + (m & 2047);
}
#endif
uint8_t pix_lut[256] __attribute__((aligned(4)));   /* palette index -> bitmap index (transparency, index 0 remap) */
/* 4bpp fast path: one byte of tile data (2 pixels) -> 2 bitmap bytes, per 16-colour bank */
static uint16_t blut4[16][256];
static uint32_t blut4_gen[16], lut_gen = 1;
static const uint16_t *get_blut4(uint32_t paloff)
{
	uint32_t bank = (paloff >> 4) & 15;
	uint16_t *b = blut4[bank];
	if (blut4_gen[bank] != lut_gen) {
		blut4_gen[bank] = lut_gen;
		extern uint8_t pix_lut[256];
		uint8_t t[16];
		for (int i = 0; i < 16; i++) t[i] = pix_lut[(paloff + i) & 0xff];
		for (int v = 0; v < 256; v++) b[v] = t[v >> 4] | (t[v & 15] << 8);
	}
	return b;
}
static int lut_ident;   /* pix_lut[i] == i for all i: 8bpp tile rows can be copied verbatim */
static void build_pix_lut(void)
{
	int id = 1;
	for (int i = 0; i < 256; i++) { uint8_t v = is_transp(i) ? 0 : (i ? i : bg_remap0); if (bg_alias && i == (int)bg_alias) v = bg_alias_to; pix_lut[i] = v; id &= v == i; }
	lut_ident = id;
}


#ifdef PC_FAKE_HW
static void draw_cell_old(layer_t *L, int cx, int cy, int tw, int th, uint32_t tile, uint32_t gfx,
	uint32_t nc, uint32_t paloff, int flipx, int flipy)
{
	volatile uint16_t *dst0 = L->bmp + ((cy * th) * 512 + cx * tw) / 2;
	uint32_t bpr = nc * tw / 16;
	uint32_t base = gfx + bpr * th * tile;
	uint8_t row[64];
	for (int y = 0; y < th; y++) {
		uint32_t m = base + bpr * (flipy ? (th - 1 - y) : y);
		uint32_t bits = 0, nbits = 0;
		for (int x = 0; x < tw; x++) {
			bits <<= nc;
			if (nbits < nc) {
				uint16_t b = spg_mem_read(m++);
				b = (b << 8) | (b >> 8);
				bits |= (uint32_t)b << (nc - nbits);
				nbits += 16;
			}
			nbits -= nc;
			uint32_t idx = (paloff + (bits >> 16)) & 0xff;
			bits &= 0xffff;
			row[flipx ? (tw - 1 - x) : x] = pix_lut[idx];
		}
		volatile uint16_t *d = dst0 + y * 256;
		for (int x = 0; x < tw; x += 2) *d++ = row[x] | (row[x + 1] << 8);
	}
}
#endif
/* decode one row of SPG tile pixels (nc bits each) through lut[(paloff + v) & 0xff] */
static inline __attribute__((always_inline)) void decode_row(const uint16_t *w, uint32_t bpr, uint32_t nc, int tw, uint8_t *r, const uint8_t *lut, uint32_t paloff)
{
	if (nc == 8) {
		for (uint32_t k = 0; k < bpr; k++) {
			uint32_t b = w[k];
			r[0] = lut[(paloff + b) & 0xff]; r[1] = lut[(paloff + (b >> 8)) & 0xff]; r += 2;
		}
	} else if (nc == 4) {
		for (uint32_t k = 0; k < bpr; k++) {
			uint32_t b = w[k];
			r[0] = lut[(paloff + ((b >> 4) & 15)) & 0xff]; r[1] = lut[(paloff + (b & 15)) & 0xff];
			r[2] = lut[(paloff + ((b >> 12) & 15)) & 0xff]; r[3] = lut[(paloff + ((b >> 8) & 15)) & 0xff]; r += 4;
		}
	} else if (nc == 6) {
		for (uint32_t k = 0; k < bpr; k += 3) {
			uint32_t s0 = ((w[k] & 0xff) << 8) | (w[k] >> 8);
			uint32_t s1 = ((w[k + 1] & 0xff) << 8) | (w[k + 1] >> 8);
			uint32_t s2 = ((w[k + 2] & 0xff) << 8) | (w[k + 2] >> 8);
			uint32_t hi = (s0 << 8) | (s1 >> 8);              /* 24 bits: pixels 0-3 */
			uint32_t lo = ((s1 & 0xff) << 16) | s2;           /* 24 bits: pixels 4-7 */
			r[0] = lut[(paloff + (hi >> 18)) & 0xff]; r[1] = lut[(paloff + ((hi >> 12) & 63)) & 0xff];
			r[2] = lut[(paloff + ((hi >> 6) & 63)) & 0xff]; r[3] = lut[(paloff + (hi & 63)) & 0xff];
			r[4] = lut[(paloff + (lo >> 18)) & 0xff]; r[5] = lut[(paloff + ((lo >> 12) & 63)) & 0xff];
			r[6] = lut[(paloff + ((lo >> 6) & 63)) & 0xff]; r[7] = lut[(paloff + (lo & 63)) & 0xff];
			r += 8;
		}
	} else {
		uint32_t bits = 0, nbits = 0, k = 0;
		for (int x = 0; x < tw; x++) {
			bits <<= nc;
			if (nbits < nc) {
				uint16_t b = w[k++];
				b = (b << 8) | (b >> 8);
				bits |= (uint32_t)b << (nc - nbits);
				nbits += 16;
			}
			nbits -= nc;
			r[x] = lut[(paloff + (bits >> 16)) & 0xff];
			bits &= 0xffff;
		}
	}
}

static struct { uint32_t key, key2, frame; } tc_tag[128];
static uint8_t tc_data[128][256] __attribute__((aligned(4)));
static uint32_t tc_frame = 1;
/* draw one tile cell into the 8bpp bitmap */
static void draw_cell(layer_t *L, int cx, int cy, int tw, int th, uint32_t tile, uint32_t gfx,
	uint32_t nc, uint32_t paloff, int flipx, int flipy)
{
#ifdef PC_FAKE_HW
	if (tile && getenv("OLDCELL")) { draw_cell_old(L, cx, cy, tw, th, tile, gfx, nc, paloff, flipx, flipy); return; }
#endif
	volatile uint16_t *dst0 = L->bmp + ((cy * th) * 512 + cx * tw) / 2;
	VSTAT_INC(cells_drawn);
	if (!tile) {
		for (int y = 0; y < th; y++) {
			volatile uint32_t *d = (volatile uint32_t *)(dst0 + y * 256);
			for (int x = 0; x < tw; x += 4) *d++ = 0;
		}
		return;
	}
	/* decoded-tile cache (valid for one video frame): repeated tiles are just copied */
	uint8_t *cache = 0;
	if (tw * th <= 256) {
		uint32_t key = tile | (paloff << 16) | ((uint32_t)flipx << 24) | ((uint32_t)flipy << 25) | ((uint32_t)(tw + th) << 26);
		uint32_t key2 = gfx ^ (nc << 24);
		uint32_t h = ((key ^ key2 * 0x27d4eb2du) * 0x9E3779B1u) >> 25;   /* 128 entries */
		cache = tc_data[h];
		if (tc_tag[h].key == key && tc_tag[h].key2 == key2 && tc_tag[h].frame == tc_frame) {
			const uint32_t *src = (const uint32_t *)cache;
			if (tw == 8) {
				volatile uint32_t *d = (volatile uint32_t *)dst0;
				for (int y = 0; y < th; y++, d += 128, src += 2) { uint32_t a = src[0], b = src[1]; d[0] = a; d[1] = b; }
			} else
			for (int y = 0; y < th; y++) {
				volatile uint32_t *d = (volatile uint32_t *)(dst0 + y * 256);
				for (int x = 0; x < tw; x += 4) *d++ = *src++;
			}
			VSTAT_INC(tiles_drawn);
			return;
		}
		tc_tag[h].key = key; tc_tag[h].key2 = key2; tc_tag[h].frame = tc_frame;
	}
	uint32_t bpr = nc * tw / 16;
	uint32_t base = gfx + bpr * th * tile;
	uint8_t rowbuf[64] __attribute__((aligned(4)));
	uint16_t wbuf[32];
	const uint16_t *bl4 = nc == 4 ? get_blut4(paloff) : 0;
	for (int y = 0; y < th; y++) {
		uint8_t *row = cache ? cache + y * tw : rowbuf;
		uint32_t m = (base + bpr * (flipy ? (th - 1 - y) : y)) & 0x3fffff;
		const uint16_t *w = gfx_ptr(m, bpr);
		if (!w) { for (uint32_t k = 0; k < bpr; k++) wbuf[k] = spg_mem_read(m + k); w = wbuf; }
		uint8_t *r = row;
		if (nc == 4) {
			uint32_t *r32 = (uint32_t *)row;
			for (uint32_t k = 0; k < bpr; k++) { uint32_t b = w[k]; r32[k] = bl4[b & 0xff] | ((uint32_t)bl4[b >> 8] << 16); }
		} else if (nc == 8) {
			/* 8bpp: palette offset is always 0 */
			uint32_t *r32 = (uint32_t *)row;
			if (lut_ident)
				for (uint32_t k = 0; k < bpr; k += 2) r32[k >> 1] = w[k] | ((uint32_t)w[k + 1] << 16);
			else
				for (uint32_t k = 0; k < bpr; k += 2) {
					uint32_t b0 = w[k], b1 = w[k + 1];
					r32[k >> 1] = pix_lut[b0 & 0xff] | (pix_lut[b0 >> 8] << 8) | (pix_lut[b1 & 0xff] << 16) | ((uint32_t)pix_lut[b1 >> 8] << 24);
				}
		} else
			decode_row(w, bpr, nc, tw, row, pix_lut, paloff);
		if (flipx) for (int a = 0, b2 = tw - 1; a < b2; a++, b2--) { uint8_t t = row[a]; row[a] = row[b2]; row[b2] = t; }
		volatile uint32_t *d = (volatile uint32_t *)(dst0 + y * 256);
		const uint32_t *rs = (const uint32_t *)row;
		for (int x = 0; x < tw; x += 4) *d++ = *rs++;
	}
	VSTAT_INC(tiles_drawn);
}

/* RAM change detection (16-word chunks), refreshed once per frame */
#define RAM_CHUNKS (0x2800 / 16)
/* per 16-word RAM chunk: two independent 32-bit signatures of its last seen contents
   (much less memory traffic than a full copy: the copy did not fit the data cache) */
static uint32_t ram_sig[0x2800 / 16][2] __attribute__((aligned(8)));
static uint32_t ram_chg[(RAM_CHUNKS + 31) / 32];
/* evaluated lazily: only the RAM ranges the video actually uses are compared (once per frame) */
static uint16_t ram_stamp[RAM_CHUNKS];
static uint16_t ram_frame = 1;
static void scan_ram_changes(void)
{
	if (++ram_frame == 0) { memset(ram_stamp, 0, sizeof(ram_stamp)); ram_frame = 1; }
}
static inline uint32_t ror32(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }
#ifndef PC_FAKE_HW
typedef struct { const uint32_t *ram; uint16_t *stamp; uint32_t (*sig)[2]; uint32_t *chg; } ram_eval_ctx_t;
extern void ram_eval_asm(uint32_t c0, uint32_t c1, uint32_t fr, const ram_eval_ctx_t *ctx);
static const ram_eval_ctx_t ram_ctx = { (const uint32_t *)spgm.ram, ram_stamp, ram_sig, ram_chg };
static inline void ram_eval(uint32_t c0, uint32_t c1) { ram_eval_asm(c0, c1, ram_frame, &ram_ctx); }
#else
/* same signatures as vidasm.s */
static void ram_eval(uint32_t c0, uint32_t c1)
{
	const uint32_t *cur = (const uint32_t *)spgm.ram;
	uint16_t fr = ram_frame;
	for (uint32_t c = c0; c <= c1; c++) {
		if (ram_stamp[c] == fr) continue;
		ram_stamp[c] = fr;
		const uint32_t *p = cur + c * 8;
		uint32_t sm = p[0], x = p[0];
		for (int k = 1; k < 8; k++) { sm = sm * 0x9E3779B1u + p[k]; x ^= ror32(p[k], (5 * k) & 31); }
		uint32_t *q = ram_sig[c];
		uint32_t bit = 1u << (c & 31);
		if (q[0] != sm || q[1] != x) { q[0] = sm; q[1] = x; ram_chg[c >> 5] |= bit; }
		else ram_chg[c >> 5] &= ~bit;
	}
}
#endif
/* any RAM chunk changed in [a, a+len) ? (addresses in words) */
static int ram_changed(uint32_t a, uint32_t len)
{
	if (a >= 0x2800) return 0;
	uint32_t e = a + len;
	if (e > 0x2800) e = 0x2800;
	uint32_t c0 = a >> 4, c1 = (e - 1) >> 4;          /* inclusive chunk range */
	ram_eval(c0, c1);
	uint32_t w0 = c0 >> 5, w1 = c1 >> 5;
	for (uint32_t w = w0; w <= w1; w++) {
		uint32_t m = ram_chg[w];
		if (!m) continue;
		if (w == w0) m &= ~0u << (c0 & 31);
		if (w == w1 && (c1 & 31) != 31) m &= (2u << (c1 & 31)) - 1;
		if (m) return 1;
	}
	return 0;
}

static inline uint16_t rd_map(uint32_t a) { return a < 0x2800 ? spgm.ram[a] : spg_mem_read(a); }

#ifdef PC_FAKE_HW
static int defer_off_init = -1;
#define defer_off (defer_off_init < 0 ? (defer_off_init = getenv("NODEFER") != 0) : defer_off_init)
#else
#define defer_off 0
#endif
/* SPG bitmap ("line map") mode: each screen line has its own source address; drawn line by line
 * into the layer's 8bpp bitmap (screen line y -> bitmap row y, no DS scrolling). */
static uint32_t bm_sig[2][256], bm_gen[2];
static void update_bitmap(int which)
{
	layer_t *L = &layers[which];
	uint16_t *regs = &spg.vregs[which ? 0x18 : 0x12];
	uint32_t attr = regs[0], yscroll = spg.vregs[which ? 0x17 : 0x11];
	uint32_t nc = ((attr & 3) + 1) << 1;
	uint32_t po = (attr & 0x0f00) >> 4; po >>= nc; po <<= nc;
	uint32_t bpr = nc * 320 / 16;
	if (bm_gen[which] != lut_gen || L->invalid != 2) {
		/* (re)entering bitmap mode or palette mapping changed: redraw every line */
		if (L->invalid != 2) for (int y = 0; y < 256; y++) for (int x = 160; x < 256; x++) L->bmp[y * 256 + x] = 0;
		for (int y = 0; y < 256; y++) bm_sig[which][y] = 0xffffffff;
		bm_gen[which] = lut_gen;
		L->invalid = 2;              /* 2: holds bitmap-mode content (tile mode must redraw everything) */
	}
	uint8_t row[320] __attribute__((aligned(4)));
	uint16_t wbuf[160];
	for (int y = 0; y < 240; y++) {
		uint32_t real = (y + yscroll) & 0xff;
		uint32_t tile = spg_mem_read(regs[2] + real);
		uint16_t pal = spg_mem_read(regs[3] + real / 2);
		pal = (y & 1) ? (pal >> 8) : (pal & 0xff);
		uint32_t src = (tile | ((uint32_t)pal << 16)) & 0x3fffff;
		const uint16_t *w = gfx_ptr(src, bpr);
		if (!w || src + bpr > 0x400000) { for (uint32_t k = 0; k < bpr; k++) wbuf[k] = spg_mem_read((src + k) & 0x3fffff); w = wbuf; }
		uint32_t sig = src * 0x9E3779B1u ^ (po << 24) ^ nc;
		if (src < 0x4000 || (spg.extram && src >= 0x3e0000)) {
			/* writable memory: include the content */
			uint32_t h = 0;
			for (uint32_t k = 0; k < bpr; k++) h = (h << 5 | h >> 27) ^ w[k];
			sig ^= h * 0x85ebca6bu;
		}
		if (sig == bm_sig[which][y]) continue;
		bm_sig[which][y] = sig;
		decode_row(w, bpr, nc, 320, row, pix_lut, po);
		volatile uint16_t *d = L->bmp + y * 256;
		for (int x = 0; x < 320; x += 2) *d++ = row[x] | (row[x + 1] << 8);
	}
}

static void update_layer(int which)
{
	layer_t *L = &layers[which];
	uint16_t *regs = &spg.vregs[which ? 0x18 : 0x12];
	uint32_t attr = regs[0], ctrl = regs[1];
	uint32_t seg = spg.vregs[which ? 0x21 : 0x20];
	if ((ctrl & 8) && (ctrl & 1) && !(ctrl & 0x80)) { update_bitmap(which); return; }
	if (!(ctrl & 8) || (ctrl & 1)) {
#ifdef PC_FAKE_HW
		if (getenv("VINV")) fprintf(stderr, "f%d L%d disabled ctrl %x\n", spg.frame, which, ctrl);
#endif
		L->invalid = 1; return;
	}   /* disabled (changes are not tracked: redraw when enabled again) or bitmap mode */

	uint32_t cfg = (attr & 0x0fff) | ((ctrl & 0x06) << 16) | (seg << 20);
	int full = 0;
	if (cfg != L->cfg || regs[2] != L->tmap || regs[3] != L->amap) {
#ifdef PC_FAKE_HW
		if (getenv("VINV")) fprintf(stderr, "f%d L%d cfg %x->%x tmap %x->%x amap %x->%x\n", spg.frame, which, L->cfg, cfg, L->tmap, regs[2], L->amap, regs[3]);
#endif
		L->cfg = cfg; L->tmap = regs[2]; L->amap = regs[3];
		layer_invalidate(L);
	}
	if (L->invalid) { full = 1; L->invalid = 0; }
#ifdef PC_FAKE_HW
	if (getenv("VSTAT")) { static int n; if (n++ % 50 == 0) fprintf(stderr, "L%d full %d cfg %x tmap %x amap %x\n", which, full, L->cfg, L->tmap, L->amap); }
#endif

	int tw_sh = (attr >> 4) & 3, th_sh = (attr >> 6) & 3;
	int tw = 8 << tw_sh, th = 8 << th_sh;
	int ncx = 512 / tw, ncy = 256 / th;
	int ncx_sh = 6 - tw_sh;
	uint32_t ncells = ncx * ncy;
	uint32_t nc = ((attr & 3) + 1) << 1;
	uint32_t gfx = seg * 0x40;
	uint32_t words = (nc * tw / 16) * th;
	uint32_t tmap = regs[2], amap = regs[3];
	int no_exattr = (ctrl & 2) != 0, single = (ctrl & 4) != 0;
	L->tw = tw; L->th = th; L->ncx = ncx; L->ncy = ncy; L->nc = nc; L->gfx = gfx; L->attr = attr;
	build_vis_masks(L);
	if (full) { memset(L->stale, 0, sizeof(L->stale)); L->nstale = 0; }

	/* tiles whose graphics lie in RAM and changed this frame (only tiles this layer uses are compared) */
	static uint32_t tchg[2048 / 32];
	int have_tchg = 0;
	if (gfx < 0x2800 && !full) {
		uint32_t tmax = (0x2800 - gfx + words - 1) / words;
		if (tmax > 2048) tmax = 2048;
		/* range of used tiles that lie in RAM */
		int tlo = -1, thi = -1;
		for (uint32_t k = 0; k < (tmax + 31) / 32; k++) {
			uint32_t u = L->used[k];
			if (k == tmax / 32 && (tmax & 31)) u &= (1u << (tmax & 31)) - 1;
			if (!u) continue;
			if (tlo < 0) tlo = k * 32 + __builtin_ctz(u);
			thi = k * 32 + 31 - __builtin_clz(u);
		}
		if (tlo >= 0) {
			uint32_t lo = gfx + tlo * words, hi = gfx + (thi + 1) * words;
			if (hi > 0x2800) hi = 0x2800;
			uint32_t c0 = lo >> 4, c1 = (hi - 1) >> 4;
			ram_eval(c0, c1);
			int cleared = 0;
			for (uint32_t w = c0 >> 5; w <= (c1 >> 5); w++) {
				uint32_t m = ram_chg[w];
				while (m) {
					uint32_t c = w * 32 + __builtin_ctz(m);
					m &= m - 1;
					if (c < c0 || c > c1) continue;
					uint32_t a0 = c * 16 < gfx ? gfx : c * 16, a1 = c * 16 + 15;
					uint32_t t0 = (a0 - gfx) / words, t1 = (a1 - gfx) / words;
					if (t1 >= tmax) t1 = tmax - 1;
					for (uint32_t t = t0; t <= t1; t++) {
						if (!(L->used[t >> 5] & (1u << (t & 31)))) continue;
						if (!cleared) { memset(tchg, 0, sizeof(tchg)); cleared = 1; }
						tchg[t >> 5] |= 1u << (t & 31);
						have_tchg = 1;
					}
				}
			}
		}
	}
	int gfx_ram = have_tchg;
	int map_in_ram = !single && tmap < 0x2800;
	int amap_in_ram = !single && amap < 0x2800;
	if (!full) {
		int map_chg = ram_changed(tmap, single ? 1 : ncells) || (!no_exattr && ram_changed(amap, single ? 1 : ncells / 2));
		if (single && map_chg) full = 1;
		if (!map_chg && !gfx_ram) return;
	}

	if (full) memset(L->used, 0, sizeof(L->used));
	uint32_t i = 0;
	while (i < ncells) {
		uint32_t gend = ncells;
		if (!full) {
			/* find the next cell that needs attention */
			int need = 0;
			uint32_t ti = (tmap + i) >> 4;
			if (map_in_ram && (ram_chg[ti >> 5] & (1u << (ti & 31)))) need = 1;
			if (!need && !no_exattr && amap_in_ram) {
				uint32_t ai = (amap + i / 2) >> 4;
				if (ram_chg[ai >> 5] & (1u << (ai & 31))) need = 1;
			}
			if (!need && have_tchg) {
				uint32_t t = L->cell[i] & 0xffff;
				if (t && t < 2048 && (tchg[t >> 5] & (1u << (t & 31)))) need = 1;
			}
			if (!need) {
				/* skip to the next cell; jump whole map chunks when no tile graphics changed */
				uint32_t nxt = ((tmap + i) | 15) + 1 - tmap;
				if (!no_exattr) { uint32_t na = ((((amap + i / 2) | 15) + 1 - amap) * 2); if (na < nxt) nxt = na; }
				if (nxt <= i) nxt = i + 1;
				if (nxt > ncells) nxt = ncells;
				if (!have_tchg) { i = nxt; continue; }
				/* same map chunk: only cells showing a changed tile need work */
				for (i++; i < nxt; i++) {
					uint32_t t = L->cell[i] & 0xffff;
					if (t && t < 2048 && (tchg[t >> 5] & (1u << (t & 31)))) break;
				}
				continue;
			}
			gend = i + 1;
			VSTAT_INC(cells_checked);
		}
		for (; i < gend; i++) {
			uint32_t cx = i & (ncx - 1);
			/* off-screen: only remember that the cell must be (re)drawn when it scrolls into view */
			if (!defer_off && !cell_visible_fast(cx, i >> ncx_sh)) {
				if (!(L->stale[i >> 5] & (1u << (i & 31)))) { L->stale[i >> 5] |= 1u << (i & 31); L->nstale++; }
				continue;
			}
			uint32_t tile = single ? rd_map(tmap) : rd_map(tmap + i);
			uint32_t tattr = attr;
			if (!no_exattr && tile) {
				uint16_t ex = single ? rd_map(amap) : rd_map(amap + i / 2);
				ex = (cx & 1) ? (ex >> 8) : (ex & 0xff);
				tattr = (tattr & ~0x0f0c) | ((ex >> 2) & 0x000c) | ((ex << 8) & 0x0f00);
			}
			uint32_t key = tile ? (tile | ((tattr & 0x0f0c) << 16)) : 0;
			if (!full && key == L->cell[i]) {
				if (!(have_tchg && tile && tile < 2048 && (tchg[tile >> 5] & (1u << (tile & 31))))) continue;
			}
			L->cell[i] = key;
			if (tile < 2048) L->used[tile >> 5] |= 1u << (tile & 31);
			uint32_t paloff = (tattr & 0x0f00) >> 4;
			paloff >>= nc; paloff <<= nc;
			if (L->stale[i >> 5] & (1u << (i & 31))) { L->stale[i >> 5] &= ~(1u << (i & 31)); L->nstale--; }
			draw_cell(L, cx, i >> ncx_sh, tw, th, tile, gfx, nc, paloff, (tattr & 4) != 0, (tattr & 8) != 0);
		}
	}
}

/* draw cells that scrolled into view since their content changed */
static void flush_cell(layer_t *L, uint32_t i, int cx, int cy)
{
	/* the map may have changed while the cell was off-screen: read it now */
	int single = (L->cfg >> 18) & 1, no_exattr = (L->cfg >> 17) & 1;
	uint32_t tile = single ? rd_map(L->tmap) : rd_map(L->tmap + i);
	uint32_t tattr = L->attr;
	if (!no_exattr && tile) {
		uint16_t ex = single ? rd_map(L->amap) : rd_map(L->amap + i / 2);
		ex = (cx & 1) ? (ex >> 8) : (ex & 0xff);
		tattr = (tattr & ~0x0f0c) | ((ex >> 2) & 0x000c) | ((ex << 8) & 0x0f00);
	}
	uint32_t key = tile ? (tile | ((tattr & 0x0f0c) << 16)) : 0;
	L->cell[i] = key;
	if (tile < 2048) L->used[tile >> 5] |= 1u << (tile & 31);
	uint32_t paloff = (tattr & 0x0f00) >> 4;
	paloff >>= L->nc; paloff <<= L->nc;
	draw_cell(L, cx, cy, L->tw, L->th, tile, L->gfx, L->nc, paloff, (tattr & 4) != 0, (tattr & 8) != 0);
}

/* draw stale cells in columns [c0, c1) of row cy */
static void flush_span(layer_t *L, uint32_t rowbase, int cy, int c0, int c1)
{
	while (c0 < c1) {
		uint32_t i0 = rowbase + c0;
		int n = 32 - (i0 & 31);
		if (n > c1 - c0) n = c1 - c0;
		uint32_t m = (n == 32 ? 0xffffffffu : ((1u << n) - 1)) << (i0 & 31);
		uint32_t *w = &L->stale[i0 >> 5];
		uint32_t hit = *w & m;
		if (hit) {
			*w &= ~hit;
			L->nstale -= __builtin_popcount(hit);
			do {
				uint32_t b = __builtin_ctz(hit);
				hit &= hit - 1;
				uint32_t i = (i0 & ~31u) + b;
				flush_cell(L, i, i - rowbase, cy);
			} while (hit);
		}
		c0 += n;
	}
}

static void flush_stale(layer_t *L)
{
	if (!L->nstale) return;
	int cx0 = (vis_x0 & 511) / L->tw, cy0 = (vis_y0 & 255) / L->th;
	int ncols = vis_w / L->tw + 2, nrows = vis_h / L->th + 2;
	if (ncols > L->ncx) ncols = L->ncx;
	if (nrows > L->ncy) nrows = L->ncy;
	int first = L->ncx - cx0 < ncols ? L->ncx - cx0 : ncols;   /* columns before the wrap */
	int cy = cy0;
	for (int r = 0; r < nrows && L->nstale; r++, cy = (cy + 1 == L->ncy) ? 0 : cy + 1) {
		uint32_t rowbase = cy * L->ncx;
		flush_span(L, rowbase, cy, cx0, cx0 + first);
		if (first < ncols) flush_span(L, rowbase, cy, 0, ncols - first);
	}
}

/* --------------------------------------------------------- sprite textures */

#define TEX_BYTES (256 * 1024)
static uint32_t tex_limit = TEX_BYTES;     /* 128KB in smooth mode (bank D is the capture buffer) */
#define TEX_HASH_BITS 11
#define TEX_HASH (1 << TEX_HASH_BITS)
typedef struct { uint32_t key, key2; uint32_t off; } tex_ent_t;
static tex_ent_t tex_tab[TEX_HASH];
static uint32_t tex_used;
static uint8_t tex_stage[64 * 1024] __attribute__((aligned(32)));  /* pending uploads */
/* the menu UI borrows the staging buffer while no game runs */
uint8_t *video_scratch(void) { return tex_stage; }
typedef struct { uint32_t off, len, stage; } upload_t;
static upload_t uploads[512];
static int n_uploads;
static uint32_t stage_used;

typedef struct { uint32_t addr, key2, off, epoch; uint16_t attr; uint8_t fmt; } spr_cache_t;
static spr_cache_t spr_cache[256];
static uint32_t tex_epoch = 1;

static void tex_flush(void)
{
	tex_epoch++;
	memset(tex_tab, 0, sizeof(tex_tab));
	tex_used = 0;
	vstats.tex_flushes++;
}

/* returns VRAM byte offset of the converted graphics, or 0xffffffff */
static uint32_t transp_sig(uint32_t po, uint32_t nc)
{
	uint32_t n = 1u << nc, sig = 0x9e3779b9u ^ po;
	for (uint32_t i = 0; i < n; i += 32) {
		uint32_t w = transp_mask[((po + i) >> 5) & 7];
		if (n < 32) w = (w >> ((po + i) & 31)) & ((1u << n) - 1);
		sig = (sig ^ w) * 0x01000193u;
	}
	return sig | 1;
}

/* per-frame memo of palette properties (sprites mostly share a handful of palettes) */
typedef struct { uint32_t stamp, sig; uint32_t transp; } pinfo_t;
static pinfo_t pinfo[4][16];
static uint32_t pstamp = 1;
static __attribute__((noinline)) void pinfo_fill(pinfo_t *pi, uint32_t po, uint32_t nc)
{
	pi->stamp = pstamp;
	pi->sig = transp_sig(po, nc);
	pi->transp = is_transp(po) || tex_remap(po, 1u << nc) != 0;
}
static inline __attribute__((always_inline)) pinfo_t *get_pinfo(uint32_t po, uint32_t nc)
{
	pinfo_t *pi = &pinfo[(nc >> 1) - 1][(po >> 4) & 15];
	if (__builtin_expect(pi->stamp != pstamp, 0)) pinfo_fill(pi, po, nc);
	return pi;
}

static uint32_t get_texture(uint32_t addr, int w, int h, uint32_t nc, uint32_t po, int *fmt)
{
	uint32_t key2 = get_pinfo(po, nc)->sig;
	int dsbpp = (nc == 2) ? 2 : (nc == 4) ? 4 : 8;
	*fmt = (nc == 2) ? 2 : (nc == 4) ? 3 : 4;
	uint32_t key = (addr & 0x3fffff) | ((uint32_t)((w >> 3) - 1 + ((h >> 3) - 1) * 8) << 22) | ((nc >> 1) << 28) | 0x80000000u;
	if (addr < 0x4000) key ^= 0x40000000u ^ (uint32_t)spg.frame;   /* RAM graphics: never cache across frames */
#ifdef PC_FAKE_HW
	if (getenv("TEXDBG")) { static int n; if (n++ < 40 || (n % 500) == 0) fprintf(stderr, "tex addr %06x w %d h %d nc %d po %d frame %d\n", addr, w, h, nc, po, spg.frame); }
#endif
	uint32_t h0 = ((key ^ (key2 * 0x85ebca6bu)) * 0x9E3779B1u) >> (32 - TEX_HASH_BITS);
	for (int p = 0; p < 16; p++) {
		tex_ent_t *e = &tex_tab[(h0 + p) & (TEX_HASH - 1)];
		if (e->key == key && e->key2 == key2) return e->off;
		if (e->key == 0) {
			uint32_t len = (uint32_t)w * h * dsbpp / 8;
			if (tex_used + len > tex_limit) { tex_flush(); return get_texture(addr, w, h, nc, po, fmt); }
			if (stage_used + len > sizeof(tex_stage) || n_uploads >= 512) return 0xffffffff;
			/* convert into staging buffer */
			uint32_t remap0 = tex_remap(po, 1u << nc);
			/* palette lookup for this bank: transparent -> 0, opaque 0 -> remap slot */
			static uint8_t tlut[256];
			static uint32_t tlut_key = 0xffffffff;
			uint32_t tk = (po & 0xff) | (nc << 8) | (remap0 << 12) | (pstamp << 20);
			if (tk != tlut_key) {
				tlut_key = tk;
				for (uint32_t v = 0; v < (1u << nc); v++)
					tlut[v] = is_transp((po + v) & 0xff) ? 0 : (v ? v : remap0);
			}
			uint8_t *dst = tex_stage + stage_used;
			uint32_t bpr = nc * w / 16;
			uint32_t m = addr & 0x3fffff;
			uint8_t row[256] __attribute__((aligned(4)));
			uint16_t wbuf[128];
			for (int y = 0; y < h; y++, m += bpr) {
				const uint16_t *src = gfx_ptr(m, bpr);
				if (!src) { for (uint32_t k = 0; k < bpr; k++) wbuf[k] = spg_mem_read(m + k); src = wbuf; }
				decode_row(src, bpr, nc, w, row, tlut, 0);
				if (dsbpp == 8) {
					const uint32_t *rs = (const uint32_t *)row; uint32_t *d = (uint32_t *)dst;
					for (int x = 0; x < w; x += 4) *d++ = *rs++;
					dst += w;
				} else if (dsbpp == 4) {
					for (int x = 0; x < w; x += 2) *dst++ = row[x] | (row[x + 1] << 4);
				} else {
					for (int x = 0; x < w; x += 4) *dst++ = row[x] | (row[x + 1] << 2) | (row[x + 2] << 4) | (row[x + 3] << 6);
				}
			}
			e->key = key;
			e->key2 = key2;
			e->off = tex_used;
			uploads[n_uploads].off = tex_used;
			uploads[n_uploads].len = len;
			uploads[n_uploads].stage = stage_used;
			n_uploads++;
			stage_used += (len + 3) & ~3;
			tex_used += (len + 7) & ~7;
			vstats.tex_converted++;
			return e->off;
		}
	}
	/* hash chain full: overwrite first slot */
	tex_tab[h0].key = 0;
	return get_texture(addr, w, h, nc, po, fmt);
}

/* ------------------------------------------------------------- 3D sprites */

typedef struct {
	int16_t x0, y0, x1, y1;             /* normalized device coords (4.12) */
	int16_t z;
	uint32_t teximage, pltt, polyfmt;
	int16_t s0, t0, s1, t1;              /* 12.4 */
} squad_t;

static squad_t quads[256];
static int n_quads;
static int16_t xtab[1024], ytab[1024];   /* SPG pixel (offset by 256) -> NDC */
static int spr_min_depth;

volatile int frame_pending;
volatile int video_building;   /* video_frame is running: the vblank IRQ must not touch the tables */
uint32_t video_stage_fill(void) { return stage_used * 4 / sizeof(tex_stage) + (n_uploads > 256); }
static int smooth, smooth_phase;
/* display mode: screen fit (320x240 scaled to 256x192) or native 1:1 with a viewport offset */
static int disp_native, disp_offx, disp_offy;
static int disp_vw = 320, disp_vh = 240;    /* visible window of the 320x240 picture, scaled to 256x192 */
static uint32_t disp_scale = 0x140;
static void build_tables(void)
{
	for (int i = 0; i < 1024; i++) {
		int p = i - 256;
		xtab[i] = (int16_t)(((p - disp_offx) * 4096 * 2) / disp_vw - 4096);
		ytab[i] = (int16_t)(4096 - ((p - disp_offy) * 4096 * 2) / disp_vh);
	}
}

/* pct: size of an SPG pixel on the DS screen (100 = native 1:1, 80 = whole 320x240 picture, 50 = half size).
 * offx 0..64 / offy 0..48 choose the visible part when the picture is cropped. */
static int win_on, win_x0, win_x1, win_y0, win_y1;
void video_set_display(int pct, int offx, int offy)
{
	int sm = 0;
	if (pct < 50) pct = 50;
	if (pct > 100) pct = 100;
	disp_vw = (25600 + pct / 2) / pct; disp_vh = (19200 + pct / 2) / pct;
	disp_offx = disp_vw >= 320 ? (320 - disp_vw) / 2 : offx * (320 - disp_vw) / 64;
	disp_offy = disp_vh >= 240 ? (240 - disp_vh) / 2 : offy * (240 - disp_vh) / 48;
	/* smaller than the screen: clip the margins with window 0 */
	win_on = disp_vw > 320 || disp_vh > 240;
	win_x0 = -disp_offx * 256 / disp_vw; win_x1 = (320 - disp_offx) * 256 / disp_vw;
	win_y0 = -disp_offy * 192 / disp_vh; win_y1 = (240 - disp_offy) * 192 / disp_vh;
	if (win_x0 < 0) win_x0 = 0;
	if (win_y0 < 0) win_y0 = 0;
	if (win_x1 > 255) win_x1 = 255;
	if (win_y1 > 192) win_y1 = 192;
	disp_native = (pct == 100);
	disp_scale = disp_vw;              /* 8.8 fixed point: vw / 256 */
	build_tables();
	if (sm != smooth) {
		smooth = sm;
		tex_limit = smooth ? 128 * 1024 : TEX_BYTES;
		tex_flush();
#ifndef PC_FAKE_HW
		VRAMCNT_D = smooth ? 0x80 : 0x8B;
		if (smooth) { volatile uint32_t *d = (volatile uint32_t *)0x06860000; for (int i = 0; i < 256 * 192 / 2; i++) d[i] = 0; }
#endif
	}
#ifndef PC_FAKE_HW
	BG3PA = disp_scale; BG3PD = disp_scale;
	BG2PA = disp_scale; BG2PD = disp_scale;
#endif
	/* sprite cache holds converted geometry only, nothing to invalidate */
}

static void build_sprites(void)
{
	n_quads = 0;
	spr_min_depth = 3;
	if (!(spg.vregs[0x42] & 1)) return;
	uint32_t gfx = 0x40 * spg.vregs[0x22];
	static const uint8_t alphas[4] = { 7, 15, 23, 31 };
	int sxo = (smooth && smooth_phase) ? 16 : 0, syo = (smooth && smooth_phase) ? 21 : 0;
	int key = 0;
	/* order by priority (stable) */
	static uint8_t order[256];
	int cnt[5] = { 0 };
	const uint16_t *sr = &spgv.vram[0x400];
	for (int n = 0; n < 256; n++) if (sr[4 * n]) cnt[((sr[4 * n + 3] >> 12) & 3) + 1]++;
	for (int p = 1; p < 5; p++) cnt[p] += cnt[p - 1];
	int total = cnt[4];
	for (int n = 0; n < 256; n++) if (sr[4 * n]) order[cnt[(sr[4 * n + 3] >> 12) & 3]++] = n;
	extern uint32_t vprof2[4]; uint32_t _ta = timer_read();
	for (int k = 0; k < total; k++) {
		{
			int n = order[k];
			uint16_t *s = &spgv.vram[0x400 + 4 * n];
			uint32_t tile = s[0];
			uint16_t attr = s[3];
			int prio = (attr >> 12) & 3;
			int w = 8 << ((attr >> 4) & 3), h = 8 << ((attr >> 6) & 3);
			int x = (int16_t)s[1], y = (int16_t)s[2];
			if (!(spg.vregs[0x42] & 2)) { x = 160 + x - w / 2; y = 128 - y - h / 2; }
			x &= 0x1ff; y &= 0x1ff;
			if (x >= 448) x -= 512;
			if (y >= 448) y -= 512;
			if (x + w <= 0 || x >= 320 || y + h <= 0 || y >= 240) { key++; continue; }
			uint32_t nc = ((attr & 3) + 1) << 1;
			uint32_t paloff = (attr & 0x0f00) >> 4; paloff >>= nc; paloff <<= nc;
			int fmt;
			uint32_t words = nc * w * h / 16;
			uint32_t taddr = (gfx + words * tile) & 0x3fffff;
			uint32_t off;
			spr_cache_t *sc = &spr_cache[n];
			pinfo_t *pi = get_pinfo(paloff, nc);
			if (taddr >= 0x4000 && sc->addr == taddr && sc->attr == (attr & 0x0ff3) && sc->epoch == tex_epoch && sc->key2 == pi->sig) {
				off = sc->off; fmt = sc->fmt;
			} else {
				off = get_texture(taddr, w, h, nc, paloff, &fmt);
				sc->addr = taddr; sc->attr = attr & 0x0ff3; sc->epoch = tex_epoch; sc->key2 = pi->sig;
				sc->off = off; sc->fmt = fmt;
				if (off == 0xffffffff) sc->epoch = 0;
			}
			if (off == 0xffffffff) continue;
			if (prio < spr_min_depth) spr_min_depth = prio;
			squad_t *q = &quads[n_quads++];
			q->x0 = xtab[x + 256] - sxo; q->x1 = xtab[x + w + 256] - sxo;
			q->y0 = ytab[y + 256] + syo; q->y1 = ytab[y + h + 256] + syo;
			q->z = 3000 - key * 3;
			key++;
			int sz_s = __builtin_ctz(w) - 3, sz_t = __builtin_ctz(h) - 3;
			int transp = pi->transp;
			q->teximage = (off >> 3) | (sz_s << 20) | (sz_t << 23) | ((uint32_t)fmt << 26) | ((uint32_t)transp << 29);
			/* palette base: 4-color format in 8 byte units, others in 16 byte units */
			q->pltt = (fmt == 2) ? (paloff * 2 / 8) : (paloff * 2 / 16);
			int alpha = (attr & 0x4000) ? alphas[spg.vregs[0x2a] & 3] : 31;
			q->polyfmt = (3 << 6) | (1 << 11) | ((uint32_t)alpha << 16) | ((uint32_t)(alpha < 31 ? (1 + (n & 31)) : 0) << 24);
			int fx = (attr & 4) != 0, fy = (attr & 8) != 0;
			q->s0 = fx ? w << 4 : 0; q->s1 = fx ? 0 : w << 4;
			q->t0 = fy ? h << 4 : 0; q->t1 = fy ? 0 : h << 4;
		}
	}
	vprof2[1] += timer_read() - _ta;
	vstats.sprites = n_quads;
}

#ifndef PC_FAKE_HW
/* geometry command list, sent to the GX FIFO by DMA in vblank (double buffered) */
#define GXL_WORDS (8 + 19 * 256)
static uint32_t gxl[2][GXL_WORDS] __attribute__((aligned(32)));
static int gxl_cur, gxl_len;
extern void dc_flush_range(const void *p, uint32_t len);
static void build_gx_list(void)
{
	uint32_t *w = gxl[gxl_cur];
	*w++ = 0x15101510; *w++ = 0; *w++ = 2;           /* MTX_MODE 0, IDENTITY, MTX_MODE 2, IDENTITY */
	*w++ = 0x20; *w++ = 0x7fff;                      /* COLOR */
	for (int i = 0; i < n_quads; i++) {
		squad_t *q = &quads[i];
		uint32_t z = (uint16_t)q->z;
		*w++ = 0x402B2A29;                           /* POLYGON_ATTR, TEXIMAGE_PARAM, PLTT_BASE, BEGIN_VTXS */
		*w++ = q->polyfmt; *w++ = q->teximage; *w++ = q->pltt; *w++ = 1;
		*w++ = 0x23222322;                           /* TEXCOORD, VTX_16, TEXCOORD, VTX_16 */
		*w++ = ((uint32_t)(uint16_t)q->t0 << 16) | (uint16_t)q->s0;
		*w++ = ((uint32_t)(uint16_t)q->y0 << 16) | (uint16_t)q->x0; *w++ = z;
		*w++ = ((uint32_t)(uint16_t)q->t1 << 16) | (uint16_t)q->s0;
		*w++ = ((uint32_t)(uint16_t)q->y1 << 16) | (uint16_t)q->x0; *w++ = z;
		*w++ = 0x23222322;
		*w++ = ((uint32_t)(uint16_t)q->t1 << 16) | (uint16_t)q->s1;
		*w++ = ((uint32_t)(uint16_t)q->y1 << 16) | (uint16_t)q->x1; *w++ = z;
		*w++ = ((uint32_t)(uint16_t)q->t0 << 16) | (uint16_t)q->s1;
		*w++ = ((uint32_t)(uint16_t)q->y0 << 16) | (uint16_t)q->x1; *w++ = z;
	}
	*w++ = 0x50; *w++ = 1;                           /* SWAP_BUFFERS (manual sort, Z buffer) */
	gxl_len = w - gxl[gxl_cur];
}
#endif

static void submit_geometry(void)
{
	G_MTX_MODE = 0; G_MTX_IDENTITY = 0;
	G_MTX_MODE = 2; G_MTX_IDENTITY = 0;
	G_COLOR = 0x7fff;
	for (int i = 0; i < n_quads; i++) {
		squad_t *q = &quads[i];
		G_POLY_FORMAT = q->polyfmt;
		G_TEXIMAGE = q->teximage;
		G_PLTT_BASE = q->pltt;
		G_BEGIN = 1;                                  /* quads */
		G_TEXCOORD = ((uint32_t)(uint16_t)q->t0 << 16) | (uint16_t)q->s0;
		G_VTX16 = ((uint32_t)(uint16_t)q->y0 << 16) | (uint16_t)q->x0; G_VTX16 = (uint16_t)q->z;
		G_TEXCOORD = ((uint32_t)(uint16_t)q->t1 << 16) | (uint16_t)q->s0;
		G_VTX16 = ((uint32_t)(uint16_t)q->y1 << 16) | (uint16_t)q->x0; G_VTX16 = (uint16_t)q->z;
		G_TEXCOORD = ((uint32_t)(uint16_t)q->t1 << 16) | (uint16_t)q->s1;
		G_VTX16 = ((uint32_t)(uint16_t)q->y1 << 16) | (uint16_t)q->x1; G_VTX16 = (uint16_t)q->z;
		G_TEXCOORD = ((uint32_t)(uint16_t)q->t0 << 16) | (uint16_t)q->s1;
		G_VTX16 = ((uint32_t)(uint16_t)q->y0 << 16) | (uint16_t)q->x1; G_VTX16 = (uint16_t)q->z;
		G_END = 0;
	}
	G_SWAP = 1;                                       /* manual translucent sort, Z buffer */
}

/* ------------------------------------------------------------ public api */

static uint16_t bgcnt[2], bg_x[2], bg_y[2], dispcnt_bg, bldcnt, bldalpha;
static uint16_t master_bright;

void video_init(void)
{
	VRAMCNT_A = 0x81;          /* main BG 0x06000000 */
	VRAMCNT_B = 0x89;          /* main BG 0x06020000 */
	VRAMCNT_C = 0x83;          /* texture slot 0 */
	VRAMCNT_D = 0x8B;          /* texture slot 1 */
	VRAMCNT_F = 0x83;          /* texture palette slot 0 */
	layers[0].bmp = (volatile uint16_t *)HWP(0x06000000);
	layers[1].bmp = (volatile uint16_t *)HWP(0x06020000);
	for (int i = 0; i < 0x20000; i++) { layers[0].bmp[i] = 0; }
	layer_invalidate(&layers[0]);
	layer_invalidate(&layers[1]);
	layers[0].cfg = layers[1].cfg = 0xffffffff;

	DISPCNT = 0x10000 | 5 | (1 << 3) | (1 << 8);
	BG3PA = 0x140; BG3PB = 0; BG3PC = 0; BG3PD = 0x140;
	BG2PA = 0x140; BG2PB = 0; BG2PC = 0; BG2PD = 0x140;
	BG0CNT = 0;
	BG_PALETTE[0] = 0;

	/* 3D */
	GXSTAT = (1 << 15);
	DISP3DCNT = (1 << 0) | (1 << 3);              /* textures, alpha blending */
	CLEAR_COLOR = 0;                              /* transparent rear plane */
	CLEAR_DEPTH = 0x7fff;
	G_VIEWPORT = 0 | (0 << 8) | (255 << 16) | (191 << 24);
	G_MTX_MODE = 0; G_MTX_IDENTITY = 0;
	G_MTX_MODE = 3; G_MTX_IDENTITY = 0;
	G_MTX_MODE = 2; G_MTX_IDENTITY = 0;
	build_tables();
	tex_flush();
	vstats.tex_flushes = 0;
}

/* new game: forget everything derived from the previous one */
void video_reset(void)
{
	lut_gen++;
	for (int i = 0; i < 0x20000; i++) layers[0].bmp[i] = 0;
	layer_invalidate(&layers[0]);
	layer_invalidate(&layers[1]);
	layers[0].cfg = layers[1].cfg = 0xffffffff;
	layers[0].nstale = layers[1].nstale = 0;
	memset(layers[0].stale, 0, sizeof(layers[0].stale)); memset(layers[1].stale, 0, sizeof(layers[1].stale));
	memset(ram_sig, 0xa5, sizeof(ram_sig));   /* never matches a real chunk signature pattern by accident */
	memset(spr_cache, 0, sizeof(spr_cache));
	n_quads = 0; n_uploads = 0; stage_used = 0;
	dispcnt_bg = 0; bldcnt = 0; master_bright = 0;
	BG_PALETTE[0] = 0;
	tex_flush();
}

/* called at the SPG's vblank: convert state, prepare uploads */
uint32_t vprof[6], vprof2[4];
extern uint32_t timer_read(void);
void video_frame(void)
{
	uint32_t t0 = timer_read();
	tc_frame++;
	if (smooth) smooth_phase ^= 1;
	update_palette();
	uint32_t t1 = timer_read();
	scan_ram_changes();
	uint32_t t2 = timer_read();
	compute_bg_remap();
	build_pix_lut();
	memcpy(tex_pal, ds_pal, sizeof(tex_pal));
	pstamp++;
	if (memcmp(transp_mask, last_transp_mask, sizeof(transp_mask)) || bg_remap0 != last_bg_remap0 || bg_alias != last_bg_alias) {
#ifdef PC_FAKE_HW
		if (getenv("VINV")) fprintf(stderr, "f%d transp/remap change remap %d->%d\n", spg.frame, last_bg_remap0, bg_remap0);
#endif
		last_bg_remap0 = bg_remap0; last_bg_alias = bg_alias;
		memcpy(last_transp_mask, transp_mask, sizeof(transp_mask));
		lut_gen++;
		layer_invalidate(&layers[0]);
		layer_invalidate(&layers[1]);
	}
	/* BG palette can be written any time */
	for (int i = 1; i < 256; i++) BG_PALETTE[i] = ds_pal[i];
	if (bg_remap0) BG_PALETTE[bg_remap0] = ds_pal[0];

	uint32_t t3 = timer_read();
	dispcnt_bg = 0;
	bldcnt = 0;
	for (int l = 0; l < 2; l++) {
		uint16_t *regs = &spg.vregs[l ? 0x18 : 0x12];
		uint16_t *scr = &spg.vregs[l ? 0x16 : 0x10];
		{
			int x0 = disp_offx > 0 ? disp_offx : 0, y0 = disp_offy > 0 ? disp_offy : 0;
			int x1 = disp_offx + disp_vw < 320 ? disp_offx + disp_vw : 320, y1 = disp_offy + disp_vh < 240 ? disp_offy + disp_vh : 240;
			vis_x0 = (scr[0] & 0x1ff) + x0; vis_y0 = (scr[1] & 0xff) + y0;
			vis_w = x1 - x0; vis_h = y1 - y0;
		}
		update_layer(l);
		if ((regs[1] & 8) && !(regs[1] & 1)) flush_stale(&layers[l]);
		int bm = (regs[1] & 8) && (regs[1] & 1) && !(regs[1] & 0x80);
		int on = ((regs[1] & 8) && !(regs[1] & 1)) || bm;
		int depth = (regs[0] >> 12) & 3;
		/* page1 -> BG3 (bitmap at 0), page2 -> BG2 (bitmap at 128KB) */
		bgcnt[l] = (3 - depth) | ((l ? 8 : 0) << 8) | (1 << 7) | (1 << 13) | (2 << 14);
		bg_x[l] = bm ? 0 : scr[0] & 0x1ff;
		bg_y[l] = bm ? 0 : scr[1] & 0xff;
		if (on) dispcnt_bg |= l ? (1 << 10) : (1 << 11);
		if (on && (regs[1] & 0x0100)) {
			/* SPG layer blending: level from 0x282a (0..3 -> 25%..100%) */
			static const uint8_t lv[4] = { 4, 8, 12, 16 };
			uint32_t a = lv[spg.vregs[0x2a] & 3];
			bldcnt = (1 << 6) | (l ? (1 << 2) : (1 << 3)) | (0x3f << 8);
			bldcnt &= ~(l ? (1 << 10) : (1 << 11));
			bldalpha = a | ((16 - a) << 8);
		}
	}
	uint32_t t4 = timer_read();
	build_sprites();
#ifndef PC_FAKE_HW
	build_gx_list();
#endif
	uint32_t t5 = timer_read();
	vprof[0] += t1 - t0; vprof[1] += t2 - t1; vprof[2] += t3 - t2; vprof[3] += t4 - t3; vprof[4] += t5 - t4; vprof[5]++;
	frame_pending = 1;
	int fade = spg.vregs[0x30] & 0xff;
	master_bright = fade ? ((2 << 14) | (fade >= 255 ? 16 : (fade * 17 + 128) >> 8)) : 0;
}

/* while paused: present a frame only if one was prepared (e.g. display mode changed) */
void video_vblank_idle(void)
{
	if (frame_pending) video_vblank();
}

/* called inside the DS vblank */
void video_vblank(void)
{
	frame_pending = 0;
	/* registers */
	uint32_t sub = (smooth && smooth_phase) ? 0xA0 : 0;      /* smooth: every other frame half an output pixel further */
	BG3CNT = bgcnt[0]; BG3X = ((uint32_t)(bg_x[0] + disp_offx) << 8) + sub; BG3Y = ((uint32_t)(bg_y[0] + disp_offy) << 8) + sub;
	BG2CNT = bgcnt[1]; BG2X = ((uint32_t)(bg_x[1] + disp_offx) << 8) + sub; BG2Y = ((uint32_t)(bg_y[1] + disp_offy) << 8) + sub;
	BG3PA = disp_scale; BG3PD = disp_scale; BG2PA = disp_scale; BG2PD = disp_scale;
	BLDCNT = bldcnt; BLDALPHA = bldalpha;
	BG0CNT = 3 - spr_min_depth;
	if (smooth) {
		/* show VRAM D and blend this frame's output 50:50 into it (cheap 2-tap filter) */
		DISPCNT = 0x20000 | (3 << 18) | 5 | (1 << 3) | (1 << 8) | dispcnt_bg;
		DISPCAPCNT = (1u << 31) | (2u << 29) | (3u << 20) | (3u << 16) | (5 << 8) | 11;   /* 11/16 new + 5/16 history: less smearing */
	} else
		DISPCNT = 0x10000 | 5 | (1 << 3) | (1 << 8) | dispcnt_bg | (win_on ? (1 << 13) : 0);
	if (win_on) {
		WIN0H = (win_x0 << 8) | win_x1; WIN0V = (win_y0 << 8) | win_y1;
		WININ = 0x3f; WINOUT = 0;
	}
	MASTER_BRIGHT = master_bright;
	vdbg[0] = DISPCNT; vdbg[1] = bgcnt[0]; vdbg[2] = bgcnt[1]; vdbg[3] = (spg.vregs[0x12] << 16) | spg.vregs[0x13];

	/* texture + palette uploads (VRAM must be mapped to the CPU meanwhile) */
	VRAMCNT_C = 0x80; if (!smooth) VRAMCNT_D = 0x80; VRAMCNT_F = 0x80;
	volatile uint16_t *texv = (volatile uint16_t *)HWP(0x06840000);
#ifndef PC_FAKE_HW
	while (DMA0CNT & 0x80000000) ;                   /* previous geometry DMA (normally long done) */
	if (stage_used) dc_flush_range(tex_stage, stage_used);
	dc_flush_range(tex_pal, sizeof(tex_pal));
	for (int i = 0; i < n_uploads; i++) {
		DMA3SAD = (uint32_t)(tex_stage + uploads[i].stage);
		DMA3DAD = (uint32_t)(texv + uploads[i].off / 2);
		DMA3CNT = 0x84000000 | ((uploads[i].len + 3) >> 2);
		while (DMA3CNT & 0x80000000) ;
	}
	DMA3SAD = (uint32_t)tex_pal; DMA3DAD = 0x06890000; DMA3CNT = 0x84000000 | 128;
	while (DMA3CNT & 0x80000000) ;
#else
	for (int i = 0; i < n_uploads; i++) {
		const uint16_t *src = (const uint16_t *)(tex_stage + uploads[i].stage);
		volatile uint16_t *dst = texv + uploads[i].off / 2;
		for (uint32_t k = 0; k < (uploads[i].len + 1) / 2; k++) dst[k] = src[k];
	}
	volatile uint16_t *pv = (volatile uint16_t *)HWP(0x06890000);
	for (int i = 0; i < 256; i++) pv[i] = tex_pal[i];
#endif
	vstats.uploads += n_uploads;
	n_uploads = 0; stage_used = 0;
	VRAMCNT_C = 0x83; if (!smooth) VRAMCNT_D = 0x8B; VRAMCNT_F = 0x83;

#ifndef PC_FAKE_HW
	/* geometry: let DMA feed the GX FIFO while the CPU goes on emulating */
	dc_flush_range(gxl[gxl_cur], gxl_len * 4);
	DMA0SAD = (uint32_t)gxl[gxl_cur];
	DMA0DAD = 0x04000400;
	DMA0CNT = 0x80000000 | (7u << 27) | (1u << 26) | (2u << 21) | gxl_len;
	gxl_cur ^= 1;
#else
	submit_geometry();
#endif
}

#ifdef PC_FAKE_HW
/* --------------------------------------------- PC simulation of the output */
static inline uint32_t tex_texel(int fmt, uint32_t off, int w, int s, int t)
{
	const uint8_t *tex = (const uint8_t *)HWP(0x06840000) + off;
	int i = t * w + s;
	if (fmt == 3) return (tex[i >> 1] >> ((i & 1) * 4)) & 15;
	if (fmt == 2) return (tex[i >> 2] >> ((i & 3) * 2)) & 3;
	return tex[i];
}

void video_sim_render(uint32_t out[192][256])
{
	static uint16_t c3d[192][256]; static uint8_t a3d[192][256];
	memset(a3d, 0, sizeof(a3d));
	const uint16_t *tpal = (const uint16_t *)HWP(0x06890000);
	for (int i = 0; i < n_quads; i++) {
		squad_t *q = &quads[i];
		int X0 = (q->x0 + 4096) * 256 / 8192, X1 = (q->x1 + 4096) * 256 / 8192;
		int Y0 = (4096 - q->y0) * 192 / 8192, Y1 = (4096 - q->y1) * 192 / 8192;
		int w = 8 << ((q->teximage >> 20) & 7), h = 8 << ((q->teximage >> 23) & 7);
		int fmt = (q->teximage >> 26) & 7, transp = (q->teximage >> 29) & 1;
		uint32_t off = (q->teximage & 0xffff) << 3;
		uint32_t pb = (fmt == 2) ? q->pltt * 4 : q->pltt * 8;    /* in colors */
		int alpha = (q->polyfmt >> 16) & 31;
		for (int y = Y0; y < Y1; y++) for (int x = X0; x < X1; x++) {
			if (x < 0 || x >= 256 || y < 0 || y >= 192) continue;
			int s = ((q->s0 + (q->s1 - q->s0) * (x - X0) / (X1 - X0)) >> 4);
			int t = ((q->t0 + (q->t1 - q->t0) * (y - Y0) / (Y1 - Y0)) >> 4);
			if (s < 0) s = 0; if (s >= w) s = w - 1; if (t < 0) t = 0; if (t >= h) t = h - 1;
			uint32_t v = tex_texel(fmt, off, w, s, t);
			if (transp && v == 0) continue;
			c3d[y][x] = tpal[(pb + v) & 0x1fff]; a3d[y][x] = alpha;
		}
	}
	const uint16_t *bgp = (const uint16_t *)HWP(0x05000000);
	for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++) {
		int best = 99; uint16_t col = getenv("SIMONLY") ? 0x7c1f : bgp[0];
		/* BG3, BG2, BG0 in increasing precedence for ties */
		for (int b = 0; b < 3; b++) {
			int prio, on; uint16_t c = 0; int have = 0;
			if (b < 2) {
				int l = b; /* 0 = page1/BG3, 1 = page2/BG2 */
				on = dispcnt_bg & (l ? (1 << 10) : (1 << 11));
				if (!on) continue;
				prio = bgcnt[l] & 3;
				int tx = (((uint32_t)(bg_x[l] + disp_offx) << 8) + disp_scale * x) >> 8 & 511;
				int ty = (((uint32_t)(bg_y[l] + disp_offy) << 8) + disp_scale * y) >> 8 & 255;
				const uint8_t *bmp = (const uint8_t *)layers[l].bmp;
				uint8_t idx = bmp[ty * 512 + tx];
				if (idx) { c = bgp[idx]; have = 1; }
			} else {
				prio = 3 - spr_min_depth;
				if (a3d[y][x]) { c = c3d[y][x]; have = 1; }
			}
			if (getenv("SIMONLY") && atoi(getenv("SIMONLY")) != b) have = 0;
			if (have && prio <= best) { best = prio; col = c; }
		}
		int r = col & 31, g = (col >> 5) & 31, bb = (col >> 10) & 31;
		out[y][x] = (r << 19) | (g << 11) | (bb << 3);
	}
}
#endif
