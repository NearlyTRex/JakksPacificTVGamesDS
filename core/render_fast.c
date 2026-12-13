// license:GPL-2.0+
// copyright-holders:Team Europe
/* Faster software renderer for hosts without SPG2xx-like video hardware (3DS).
 * Same output as the reference renderer render_sw.c (port of MAME spg_renderer, BSD-3-Clause), checked
 * pixel by pixel on the PC; it only avoids repeated work:
 *  - graphics words are read straight from the ROM map / RAM instead of through spg_mem_read()
 *  - the sprite table is scanned once per frame (per priority, with each sprite's line range),
 *    not 4 x 256 times per scan line
 *  - output: 15-bit colours with bit 15 = transparent (the caller converts / applies the fade). */
#include <string.h>
#include "spg.h"
#include "render_fast.h"

static uint16_t linebuf[320] __attribute__((aligned(4)));
static const uint16_t *R;
static uint32_t RM;
/* the state the picture is made from: the live emulator state, or a copy taken at the vblank */
static const uint16_t *RAMP, *VV, *VR;
static int snap;
void render_fast_source(const uint16_t *ram, const uint16_t *vram, const uint16_t *vregs)
{
	RAMP = ram; VV = vram; VR = vregs; snap = ram != 0;
}

static inline uint16_t mem(uint32_t a)
{
	a &= 0x3fffff;
	if (a >= 0x4000) return R[a & RM];
	if (a < 0x2800) return RAMP[a];
	return snap ? VV[a - 0x2800] : spg_read(a);
}

static inline uint8_t mixc(uint8_t b, uint8_t t, uint8_t a) { return ((0x20 - a) * b + a * t) >> 5; }

/* one row of a tile (or sprite) into linebuf. The pixel stream is the byte sequence low byte, high byte
 * of each word, most significant bits first (the reference swaps the bytes and shifts the bits out). */
static void draw_tilestrip(uint32_t drawmask, int blend, int flip_x, uint32_t tile_h, uint32_t tile_w,
	uint32_t gfx, uint32_t tile, uint32_t tile_scanline, int drawx, int flip_y, uint32_t paloff,
	uint32_t nc_bpp, uint32_t bits_per_row, uint32_t words_per_tile, uint8_t blendlevel)
{
	/* whole strip off screen (no wrap through the visible area): nothing to do */
	{
		int a = drawx & (int)drawmask, b = (drawx + (int)tile_w - 1) & (int)drawmask;
		if (a <= b && a >= 320) return;
	}
	const uint16_t *pal = &VV[0x300];
	uint32_t yflip = flip_y ? tile_h - 1 : 0;
	uint32_t m = gfx + words_per_tile * tile + bits_per_row * (tile_scanline ^ yflip);
	/* the words of this row */
	uint16_t wbuf[32];
	const uint16_t *w;
	uint32_t nw = (nc_bpp * tile_w + 15) / 16;
	uint32_t ma = m & 0x3fffff;
	if (ma >= 0x4000 && ma + nw <= 0x400000 && ((ma + nw - 1) & RM) == (ma & RM) + nw - 1) w = R + (ma & RM);
	else if (ma + nw <= 0x2800) w = RAMP + ma;
	else { for (uint32_t i = 0; i < nw; i++) wbuf[i] = mem(m + i); w = wbuf; }
	int x0 = drawx & (int)drawmask;
	if (!blend && x0 + (int)tile_w <= 320 && paloff + (1u << nc_bpp) <= 256 && (nc_bpp == 4 || nc_bpp == 8)) {
		/* most common cases straight from the graphics bytes */
		const uint8_t *by = (const uint8_t *)w;
		const uint16_t *pp = pal + paloff;
		uint16_t *dst = linebuf + x0;
		uint16_t rgb;
		if (nc_bpp == 4) {
			uint32_t nb = tile_w >> 1;
			if (!flip_x) {
				for (uint32_t i = 0; i < nb; i++, dst += 2) {
					uint8_t v = by[i];
					rgb = pp[v >> 4]; if (!(rgb & 0x8000)) dst[0] = rgb;
					rgb = pp[v & 15]; if (!(rgb & 0x8000)) dst[1] = rgb;
				}
			} else {
				for (uint32_t i = nb; i-- > 0; dst += 2) {
					uint8_t v = by[i];
					rgb = pp[v & 15]; if (!(rgb & 0x8000)) dst[0] = rgb;
					rgb = pp[v >> 4]; if (!(rgb & 0x8000)) dst[1] = rgb;
				}
			}
		} else {
			if (!flip_x) { for (uint32_t i = 0; i < tile_w; i++) { rgb = pp[by[i]]; if (!(rgb & 0x8000)) dst[i] = rgb; } }
			else { for (uint32_t i = 0; i < tile_w; i++) { rgb = pp[by[tile_w - 1 - i]]; if (!(rgb & 0x8000)) dst[i] = rgb; } }
		}
		return;
	}
	/* palette indices: the pixel stream is the bytes of the words in memory order (little-endian host) */
	uint8_t pix[64];
	const uint8_t *bytes = (const uint8_t *)w;
	switch (nc_bpp) {
	case 8: memcpy(pix, bytes, tile_w); break;
	case 4: for (uint32_t i = 0; i < tile_w; i += 2) { uint8_t v = bytes[i >> 1]; pix[i] = v >> 4; pix[i + 1] = v & 15; } break;
	case 2: for (uint32_t i = 0; i < tile_w; i += 4) { uint8_t v = bytes[i >> 2]; pix[i] = v >> 6; pix[i + 1] = (v >> 4) & 3; pix[i + 2] = (v >> 2) & 3; pix[i + 3] = v & 3; } break;
	default: {
		uint32_t acc = 0, n = 0, k = 0;
		for (uint32_t i = 0; i < tile_w; i++) {
			if (n < nc_bpp) { acc = (acc << 8) | bytes[k++]; n += 8; }
			n -= nc_bpp;
			pix[i] = (acc >> n) & ((1u << nc_bpp) - 1);
		}
	}
	}
	if (!blend && x0 + (int)tile_w <= 320) {
		/* common case: the whole strip on screen, no blending */
		uint16_t *dst = linebuf + x0;
		const uint16_t *pp = pal + (paloff & 0xff);
		if (paloff + (1u << nc_bpp) <= 256) {
			if (flip_x) {
				for (uint32_t x = 0; x < tile_w; x++) { uint16_t rgb = pp[pix[tile_w - 1 - x]]; if (!(rgb & 0x8000)) dst[x] = rgb; }
			} else {
				for (uint32_t x = 0; x < tile_w; x++) { uint16_t rgb = pp[pix[x]]; if (!(rgb & 0x8000)) dst[x] = rgb; }
			}
			return;
		}
	}
	/* general case: wrap at drawmask, clipping, blending */
	for (uint32_t x = 0; x < tile_w; x++) {
		int pos = (drawx + (int)x) & (int)drawmask;
		if (pos >= 320) continue;
		uint32_t p = paloff + pix[flip_x ? tile_w - 1 - x : x];
		uint16_t rgb = pal[p & 0xff];
		if (rgb & 0x8000) continue;
		if (blend && !(linebuf[pos] & 0x8000)) {
			uint16_t d = linebuf[pos];
			linebuf[pos] = (mixc((d >> 10) & 31, (rgb >> 10) & 31, blendlevel) << 10) |
				(mixc((d >> 5) & 31, (rgb >> 5) & 31, blendlevel) << 5) | mixc(d & 31, rgb & 31, blendlevel);
		} else linebuf[pos] = rgb;
	}
}

static const uint8_t blend_levels[4] = { 0x08, 0x10, 0x18, 0x20 };

static void draw_page(int scanline, int prio, const uint16_t *scroll, const uint16_t *regs, uint32_t gfxseg)
{
	uint32_t attr = regs[0], ctrl = regs[1];
	if (!(ctrl & 8)) return;
	if (((attr >> 12) & 3) != (uint32_t)prio) return;
	uint32_t gfx = gfxseg * 0x40;
	if (ctrl & 1) {
		uint32_t yscroll = scroll[1];
		int realline = (scanline + yscroll) & 0xff;
		uint32_t tile = mem(regs[2] + realline);
		uint16_t palette = mem(regs[3] + realline / 2);
		palette = (scanline & 1) ? (palette >> 8) : (palette & 0xff);
		uint32_t src = tile | (palette << 16);
		if (ctrl & 0x80) {
			for (int i = 0; i < 320; i++) { uint16_t d = mem(src + i); if (!(d & 0x8000)) linebuf[i] = d & 0x7fff; }
		} else {
			uint32_t nc = ((attr & 3) + 1) << 1;
			uint32_t po = ((attr & 0x0f00) >> 4); po >>= nc; po <<= nc;
			uint32_t bits = 0, nbits = 0;
			for (int i = 0; i < 320; i++) {
				bits <<= nc;
				if (nbits < nc) { uint16_t b = mem(src++); b = (b << 8) | (b >> 8); bits |= b << (nc - nbits); nbits += 16; }
				nbits -= nc;
				uint32_t p = po + (bits >> 16); bits &= 0xffff;
				uint16_t rgb = VV[0x300 + (p & 0xff)];
				if (!(rgb & 0x8000)) linebuf[i] = rgb;
			}
		}
		return;
	}
	uint32_t xscroll = scroll[0], yscroll = scroll[1];
	uint32_t tmap = regs[2], amap = regs[3];
	int tw_sh = (attr >> 4) & 3;
	uint32_t tile_h = 8 << ((attr >> 6) & 3), tile_w = 8 << tw_sh;
	uint32_t tcx = 512 / tile_w;
	uint32_t by = (scanline + yscroll) & 0xff;
	uint32_t y0 = by / tile_h, tsl = by % tile_h;
	uint32_t nc = ((attr & 3) + 1) << 1;
	uint32_t bpr = nc * tile_w / 16;
	uint8_t bl = blend_levels[VR[0x2a] & 3];
	uint32_t wpt = bpr * tile_h;
	int rxs = xscroll;
	if (ctrl & 0x10) rxs += (int16_t)VV[0x100 + ((scanline + yscroll) & 0xff)];
	int upper = rxs >> (tw_sh + 3);
	int endpos = (320 + tile_w) / tile_w;
	/* the tile and attribute map rows straight from RAM when they are there */
	const uint16_t *trow = 0, *arow = 0;
	if (!(ctrl & 4)) {
		uint32_t t0 = (tmap + tcx * y0) & 0x3fffff, a0 = (amap + tcx * y0 / 2) & 0x3fffff;
		if (t0 + tcx <= 0x2800) trow = RAMP + t0;
		if (a0 + tcx / 2 <= 0x2800) arow = RAMP + a0;
	}
	for (int x0 = 0; x0 < endpos; x0++) {
		uint32_t rx0 = (x0 + upper) & (tcx - 1);
		uint32_t ta = rx0 + tcx * y0;
		uint32_t tile = trow ? trow[rx0] : (ctrl & 4) ? mem(tmap) : mem(tmap + ta);
		if (!tile) continue;
		uint32_t tattr = attr, tctrl = ctrl;
		if (!(tctrl & 2)) {
			uint16_t ex = arow ? arow[rx0 >> 1] : (tctrl & 4) ? mem(amap) : mem(amap + ta / 2);
			ex = (rx0 & 1) ? (ex >> 8) : (ex & 0xff);
			tattr = (tattr & ~0x000c) | ((ex >> 2) & 0x000c);
			tattr = (tattr & ~0x0f00) | ((ex << 8) & 0x0f00);
			tctrl = (tctrl & ~0x0100) | ((ex << 2) & 0x0100);
		}
		uint32_t po = (tattr & 0x0f00) >> 4; po >>= nc; po <<= nc;
		int drawx = (x0 * tile_w) - (rxs & (tile_w - 1));
		draw_tilestrip(511, (tctrl & 0x100) != 0, (tattr & 4) != 0, tile_h, tile_w, gfx, tile, tsl, drawx,
			(tattr & 8) != 0, po, nc, bpr, wpt, bl);
	}
}

/* sprites of the frame, per priority, in table order */
typedef struct { uint16_t n, first, last, wrap; } spr_t;
static spr_t spr[4][256];
static int nspr[4];
static int spr_on;

void render_fast_begin(void)
{
	R = spg.rom; RM = spg.rom_mask;
	if (!snap) { RAMP = spgm.ram; VV = spgv.vram; VR = spg.vregs; }
	spr_on = (VR[0x42] & 1) != 0;
	nspr[0] = nspr[1] = nspr[2] = nspr[3] = 0;
	if (!spr_on) return;
	for (int n = 0; n < 256; n++) {
		const uint16_t *s = &VV[0x400 + 4 * n];
		if (!s[0]) continue;
		uint16_t attr = s[3];
		int prio = (attr >> 12) & 3;
		int16_t y = s[2];
		uint32_t tile_h = 8 << ((attr >> 6) & 3), tile_w = 8 << ((attr >> 4) & 3);
		if (!(VR[0x42] & 2)) y = (128 - y) - tile_h / 2;
		(void)tile_w;
		y &= 0x1ff;
		int first = y, last = (y + tile_h - 1) & 0x1ff;
		spr_t *e = &spr[prio][nspr[prio]++];
		e->n = n; e->first = first; e->last = last; e->wrap = first >= last;
	}
}

static void draw_sprites(int scanline, int prio, uint32_t gfx)
{
	if (!spr_on) return;
	const spr_t *l = spr[prio];
	for (int k = 0, nk = nspr[prio]; k < nk; k++) {
		const spr_t *e = &l[k];
		/* the line test of the reference renderer, done before touching the sprite data */
		if (!e->wrap) { if (scanline < e->first || scanline > e->last) continue; }
		const uint16_t *s = &VV[0x400 + 4 * e->n];
		uint32_t tile = s[0];
		int16_t x = s[1];
		uint16_t attr = s[3];
		uint32_t tile_h = 8 << ((attr >> 6) & 3), tile_w = 8 << ((attr >> 4) & 3);
		if (!(VR[0x42] & 2)) x = (160 + x) - tile_w / 2;
		x &= 0x1ff;
		int first = e->first, last = e->last;
		uint32_t nc = ((attr & 3) + 1) << 1;
		uint32_t bpr = nc * tile_w / 16;
		uint32_t wpt = bpr * tile_h;
		uint32_t po = (attr & 0x0f00) >> 4; po >>= nc; po <<= nc;
		uint8_t bl = blend_levels[VR[0x2a] & 3];
		int blend = (attr & 0x4000) != 0;
		if (first < last) {
			int sx = scanline - first;
			draw_tilestrip(0x1ff, blend, attr & 4, tile_h, tile_w, gfx, tile, sx, x, attr & 8, po, nc, bpr, wpt, bl);
		} else {
			int tf = first - 512;
			int sx = scanline - tf;
			if (sx >= 0 && scanline <= last)
				draw_tilestrip(0x1ff, blend, attr & 4, tile_h, tile_w, gfx, tile, sx, x, attr & 8, po, nc, bpr, wpt, bl);
			sx = scanline - first;
			if (sx >= 0 && scanline <= last + 512)
				draw_tilestrip(0x1ff, blend, attr & 4, tile_h, tile_w, gfx, tile, sx, x, attr & 8, po, nc, bpr, wpt, bl);
		}
	}
}

const uint16_t *render_fast_line(int scanline)
{
	for (int i = 0; i < 320; i += 2) *(uint32_t *)&linebuf[i] = 0x80008000u;
	for (int p = 0; p < 4; p++) {
		draw_page(scanline, p, &VR[0x10], &VR[0x12], VR[0x20]);
		draw_page(scanline, p, &VR[0x16], &VR[0x18], VR[0x21]);
		draw_sprites(scanline, p, 0x40 * VR[0x22]);
	}
	return linebuf;
}
