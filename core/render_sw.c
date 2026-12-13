// license:GPL-2.0+
// copyright-holders:Ryan Holtz, David Haywood, Team Europe
// derived from MAME's SPG2xx video (BSD-3-Clause, see LICENSE-MAME-BSD.txt)
/* Reference software renderer - port of MAME spg_renderer (BSD-3-Clause) */
#include <string.h>
#include "spg.h"
#include "render_sw.h"

static uint16_t linebuf[320];

static inline uint16_t mem(uint32_t a) { return spg_mem_read(a & 0x3fffff); }

static inline uint8_t mixc(uint8_t b, uint8_t t, uint8_t a) { return ((0x20 - a) * b + a * t) >> 5; }

static void draw_tilestrip(uint32_t drawmask, int blend, int flip_x, uint32_t tile_h, uint32_t tile_w,
	uint32_t gfx, uint32_t tile, uint32_t tile_scanline, int drawx, int flip_y, uint32_t paloff,
	uint32_t nc_bpp, uint32_t bits_per_row, uint32_t words_per_tile, uint8_t blendlevel)
{
	const uint16_t *pal = &spgv.vram[0x300];
	uint32_t yflip = flip_y ? tile_h - 1 : 0;
	uint32_t m = gfx + words_per_tile * tile + bits_per_row * (tile_scanline ^ yflip);
	uint32_t bits = 0, nbits = 0;
	for (int32_t i = 0; i < (int32_t)tile_w; i++) {
		int32_t x = flip_x ? (tile_w - 1 - i) : i;
		int pos = (drawx + x) & drawmask;
		bits <<= nc_bpp;
		if (nbits < nc_bpp) {
			uint16_t b = mem(m++);
			b = (b << 8) | (b >> 8);
			bits |= b << (nc_bpp - nbits);
			nbits += 16;
		}
		nbits -= nc_bpp;
		uint32_t p = paloff + (bits >> 16);
		bits &= 0xffff;
		if (pos >= 0 && pos < 320) {
			uint16_t rgb = pal[p & 0xff];
			if (!(rgb & 0x8000)) {
				if (blend && !(linebuf[pos] & 0x8000)) {
					uint16_t d = linebuf[pos];
					linebuf[pos] = (mixc((d >> 10) & 31, (rgb >> 10) & 31, blendlevel) << 10) |
						(mixc((d >> 5) & 31, (rgb >> 5) & 31, blendlevel) << 5) | mixc(d & 31, rgb & 31, blendlevel);
				} else linebuf[pos] = rgb;
			}
		}
	}
}

static const uint8_t blend_levels[4] = { 0x08, 0x10, 0x18, 0x20 };

static void draw_page(int scanline, int prio, uint16_t *scroll, uint16_t *regs, uint32_t gfxseg)
{
	uint32_t attr = regs[0], ctrl = regs[1];
	if (!(ctrl & 8)) return;
	if (((attr >> 12) & 3) != (uint32_t)prio) return;
	uint32_t gfx = gfxseg * 0x40;
	if (ctrl & 1) {
		/* linemap / bitmap */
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
				uint16_t rgb = spgv.vram[0x300 + (p & 0xff)];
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
	uint8_t bl = blend_levels[spg.vregs[0x2a] & 3];
	uint32_t wpt = bpr * tile_h;
	int rxs = xscroll;
	if (ctrl & 0x10) rxs += (int16_t)spgv.vram[0x100 + ((scanline + yscroll) & 0xff)];
	int upper = rxs >> (tw_sh + 3);
	int endpos = (320 + tile_w) / tile_w;
	for (int x0 = 0; x0 < endpos; x0++) {
		uint32_t rx0 = (x0 + upper) & (tcx - 1);
		uint32_t ta = rx0 + tcx * y0;
		uint32_t tile = (ctrl & 4) ? mem(tmap) : mem(tmap + ta);
		if (!tile) continue;
		uint32_t tattr = attr, tctrl = ctrl;
		if (!(tctrl & 2)) {
			uint16_t ex = (tctrl & 4) ? mem(amap) : mem(amap + ta / 2);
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

static void draw_sprites(int scanline, int prio, uint32_t gfx)
{
	if (!(spg.vregs[0x42] & 1)) return;
	for (int n = 0; n < 256; n++) {
		uint16_t *s = &spgv.vram[0x400 + 4 * n];
		uint32_t tile = s[0];
		int16_t x = s[1], y = s[2];
		uint16_t attr = s[3];
		if (!tile) continue;
		if (((attr >> 12) & 3) != (uint32_t)prio) continue;
		uint32_t tile_h = 8 << ((attr >> 6) & 3), tile_w = 8 << ((attr >> 4) & 3);
		if (!(spg.vregs[0x42] & 2)) {
			x = (160 + x) - tile_w / 2;
			y = (128 - y) - tile_h / 2;
		}
		x &= 0x1ff; y &= 0x1ff;
		int first = y, last = (y + tile_h - 1) & 0x1ff;
		uint32_t nc = ((attr & 3) + 1) << 1;
		uint32_t bpr = nc * tile_w / 16;
		uint32_t wpt = bpr * tile_h;
		uint32_t po = (attr & 0x0f00) >> 4; po >>= nc; po <<= nc;
		uint8_t bl = blend_levels[spg.vregs[0x2a] & 3];
		int blend = (attr & 0x4000) != 0;
		if (first < last) {
			int sx = scanline - first;
			if (sx >= 0 && scanline <= last)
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

void render_sw_line(int scanline, uint32_t *out)
{
	for (int i = 0; i < 320; i++) linebuf[i] = 0x8000;
	for (int p = 0; p < 4; p++) {
		draw_page(scanline, p, &spg.vregs[0x10], &spg.vregs[0x12], spg.vregs[0x20]);
		draw_page(scanline, p, &spg.vregs[0x16], &spg.vregs[0x18], spg.vregs[0x21]);
		draw_sprites(scanline, p, 0x40 * spg.vregs[0x22]);
	}
	int fade = spg.vregs[0x30];
	for (int i = 0; i < 320; i++) {
		uint16_t px = (linebuf[i] & 0x8000) ? 0 : linebuf[i];
		int r = (px >> 10) & 31, g = (px >> 5) & 31, b = px & 31;
		r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
		if (fade) { r -= fade; g -= fade; b -= fade; if (r < 0) r = 0; if (g < 0) g = 0; if (b < 0) b = 0; }
		out[i] = (r << 16) | (g << 8) | b;
	}
}
