// license:GPL-2.0+
// copyright-holders:Team Europe
/*
 * Bitmap UI.  Both screens are drawn into 256x192 8bpp shadow buffers and copied to
 * VRAM: top = main engine BG3 bitmap (VRAM A, 512 wide), bottom = sub engine BG3
 * bitmap (VRAM H+I, 256 wide).
 * Palette: 0..7 background colours, 8..15 text colours, 16.. blend ramps
 * (fg x bg x 3 intermediate alpha levels) for anti-aliased text.
 */
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include "../common/regs.h"
#include "ui.h"

static uint8_t sh_bot[256 * 192] __attribute__((aligned(32)));
extern uint8_t *video_scratch(void);
static uint8_t *shp(int s) { return s == UI_TOP ? video_scratch() : sh_bot; }

#define RGB(r, g, b) (((r) >> 3) | (((g) >> 3) << 5) | (((b) >> 3) << 10))
static const uint8_t base_rgb[16][3] = {
	{ 0x12, 0x17, 0x2b }, /* C_BG     */
	{ 0x22, 0x2c, 0x4e }, /* C_HEAD   */
	{ 0x2a, 0x6c, 0xd8 }, /* C_SEL    */
	{ 0x1a, 0x21, 0x3d }, /* C_PANEL  */
	{ 0x0b, 0x0e, 0x1c }, /* C_FOOT   */
	{ 0x00, 0x00, 0x00 }, /* C_BLACK  */
	{ 0xff, 0xb4, 0x1e }, /* C_ACCENT */
	{ 0x33, 0x3e, 0x66 }, /* C_LINE   */
	{ 0xff, 0xff, 0xff }, /* C_WHITE  */
	{ 0xff, 0xcc, 0x33 }, /* C_GOLD   */
	{ 0xd2, 0xd8, 0xec }, /* C_TEXT   */
	{ 0x8c, 0x96, 0xba }, /* C_DIM    */
	{ 0x8f, 0xc4, 0xff }, /* C_BLUE   */
	{ 0xff, 0x6a, 0x6a }, /* C_RED    */
	{ 0x6a, 0xe0, 0x7a }, /* C_GREEN  */
	{ 0x55, 0x60, 0x86 }, /* C_DARK   */
};

static void load_palette(volatile uint16_t *pal)
{
	for (int i = 0; i < 16; i++) pal[i] = RGB(base_rgb[i][0], base_rgb[i][1], base_rgb[i][2]);
	for (int f = 0; f < 8; f++)
		for (int b = 0; b < 8; b++)
			for (int a = 1; a <= 3; a++) {
				int c[3];
				for (int k = 0; k < 3; k++) c[k] = (base_rgb[8 + f][k] * a + base_rgb[b][k] * (4 - a)) / 4;
				pal[16 + (f * 8 + b) * 3 + (a - 1)] = RGB(c[0], c[1], c[2]);
			}
}

void ui_init(void)
{
	VRAMCNT_H = 0x81;                       /* sub BG 0x06200000 (32KB) */
	VRAMCNT_I = 0x81;                       /* sub BG 0x06208000 (16KB) */
	SUB_DISPCNT = 0x10000 | 5 | (1 << 11);  /* mode 5, BG3 */
	REG16(0x0400100E) = (1 << 7) | (1 << 14);   /* BG3: 8bpp bitmap 256x256 at 0 */
	REG16(0x04001030) = 0x100; REG16(0x04001032) = 0; REG16(0x04001034) = 0; REG16(0x04001036) = 0x100;
	REG32(0x04001038) = 0; REG32(0x0400103C) = 0;
	load_palette(SUB_BG_PALETTE);
	ui_clear(UI_BOT, C_BG);
	ui_flush(UI_BOT);
}

void ui_top_show(void)
{
	DISPCNT = 0x10000 | 5 | (1 << 11);
	BG3CNT = 0 | (1 << 7) | (1 << 13) | (2 << 14);
	BG3PA = 0x100; BG3PB = 0; BG3PC = 0; BG3PD = 0x100; BG3X = 0; BG3Y = 0;
	BLDCNT = 0; MASTER_BRIGHT = 0;
	load_palette(BG_PALETTE);
}

void ui_clear(int s, int col) { memset(shp(s), col, 256 * 192); }

void ui_rect(int s, int x, int y, int w, int h, int col)
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > 256) w = 256 - x;
	if (y + h > 192) h = 192 - y;
	if (w <= 0 || h <= 0) return;
	for (int yy = y; yy < y + h; yy++) memset(&shp(s)[yy * 256 + x], col, w);
}

static inline const ui_glyph_t *glyph(const ui_font_t *f, uint8_t c)
{
	int i = (c >= 32 && c - 32 < f->n) ? c - 32 : 0;
	return &f->gl[i];
}

int ui_textw(const ui_font_t *f, const char *t)
{
	int w = 0;
	for (; *t; t++) w += glyph(f, (uint8_t)*t)->adv;
	return w;
}

static void draw_glyph(int s, const ui_font_t *f, const ui_glyph_t *g, int x, int y, int fg)
{
	const uint8_t *p = f->px + g->off;
	int fi = fg - 8;
	for (int yy = 0; yy < f->h; yy++) {
		int py = y + yy;
		if (py < 0 || py >= 192) { p += g->w; continue; }
		uint8_t *row = &shp(s)[py * 256];
		for (int xx = 0; xx < g->w; xx++) {
			int a = *p++;
			int px = x + g->ox + xx;
			if (!a || px < 0 || px >= 256) continue;
			if (a == 4) { row[px] = fg; continue; }
			int b = row[px];
			if (b >= 16) b = ((b - 16) / 3) & 7;    /* overlapping anti-aliased pixel: use its background */
			else if (b >= 8) { if (a >= 2) row[px] = fg; continue; }
			row[px] = 16 + (fi * 8 + b) * 3 + (a - 1);
		}
	}
}

int ui_text(int s, const ui_font_t *f, int x, int y, const char *t, int fg, int maxw)
{
	int x0 = x;
	int dots = maxw ? glyph(f, 0x83)->adv : 0;
	int full = maxw ? ui_textw(f, t) : 0;
	for (; *t; t++) {
		const ui_glyph_t *g = glyph(f, (uint8_t)*t);
		if (maxw && full > maxw && x + g->adv - x0 > maxw - dots) {
			draw_glyph(s, f, glyph(f, 0x83), x, y, fg);
			x += dots;
			break;
		}
		draw_glyph(s, f, g, x, y, fg);
		x += g->adv;
	}
	return x - x0;
}

int ui_text_r(int s, const ui_font_t *f, int xr, int y, const char *t, int fg)
{
	return ui_text(s, f, xr - ui_textw(f, t), y, t, fg, 0);
}

int ui_text_c(int s, const ui_font_t *f, int xc, int y, const char *t, int fg)
{
	return ui_text(s, f, xc - ui_textw(f, t) / 2, y, t, fg, 0);
}

/* word wrap into lines of width w; returns y below the last line */
int ui_wrap(int s, const ui_font_t *f, int x, int y, int w, const char *t, int fg, int lh, int maxlines)
{
	char line[96];
	int nl = 0;
	while (*t) {
		/* longest prefix that fits, broken at a space */
		int n = 0, lastsp = -1, cw = 0;
		while (t[n] && n < 95) {
			int gw = glyph(f, (uint8_t)t[n])->adv;
			if (cw + gw > w) break;
			if (t[n] == ' ') lastsp = n;
			cw += gw; n++;
		}
		int cut = n;
		if (t[n] && lastsp > 0) cut = lastsp;
		if (cut == 0) cut = 1;
		nl++;
		if (maxlines && nl == maxlines && t[cut]) {
			ui_text(s, f, x, y, t, fg, w);       /* last allowed line: ellipsis */
			return y + lh;
		}
		memcpy(line, t, cut); line[cut] = 0;
		ui_text(s, f, x, y, line, fg, 0);
		y += lh;
		t += cut;
		while (*t == ' ') t++;
	}
	return y;
}

/* ---------------------------------------------------------- formatting */
static void vfmt(char *buf, int n, const char *fmt, va_list ap)
{
	int o = 0;
#define PUT(c) do { if (o < n - 1) buf[o++] = (c); } while (0)
	for (; *fmt; fmt++) {
		if (*fmt != '%') { PUT(*fmt); continue; }
		fmt++;
		char pad = ' '; int width = 0;
		if (*fmt == '0') { pad = '0'; fmt++; }
		while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
		char tmp[12]; int k = 0;
		switch (*fmt) {
		case 's': { const char *s = va_arg(ap, const char *); int l = strlen(s); while (l++ < width) PUT(' '); while (*s) PUT(*s++); continue; }
		case 'c': PUT((char)va_arg(ap, int)); continue;
		case 'd': case 'u': case 'x': {
			uint32_t v; int neg = 0;
			if (*fmt == 'd') { int32_t sv = va_arg(ap, int32_t); if (sv < 0) { neg = 1; v = -sv; } else v = sv; }
			else v = va_arg(ap, uint32_t);
			int base = *fmt == 'x' ? 16 : 10;
			do { int d = v % base; tmp[k++] = d < 10 ? '0' + d : 'a' + d - 10; v /= base; } while (v);
			if (neg) tmp[k++] = '-';
			while (k < width) tmp[k++] = pad;
			while (k) PUT(tmp[--k]);
			continue;
		}
		case '%': PUT('%'); continue;
		default: PUT(*fmt); continue;
		}
	}
	buf[o] = 0;
#undef PUT
}

void ui_fmt(char *buf, int n, const char *fmt, ...)
{
	va_list ap; va_start(ap, fmt); vfmt(buf, n, fmt, ap); va_end(ap);
}

int ui_printf(int s, const ui_font_t *f, int x, int y, int fg, const char *fmt, ...)
{
	char buf[128];
	va_list ap; va_start(ap, fmt); vfmt(buf, sizeof buf, fmt, ap); va_end(ap);
	return ui_text(s, f, x, y, buf, fg, 0);
}

/* ------------------------------------------------------------- badges */
int ui_badgew(const char *label) { int w = ui_textw(&font_bold, label) + 6; return w < 13 ? 13 : w; }

void ui_badge(int s, int x, int y, const char *label, int bg)
{
	int w = ui_badgew(label);
	ui_rect(s, x + 1, y, w - 2, 13, bg);
	ui_rect(s, x, y + 1, w, 11, bg);
	ui_text(s, &font_bold, x + (w - ui_textw(&font_bold, label) + 1) / 2, y, label, C_WHITE, 0);
}

/* ---------------------------------------------------------------- VRAM */
void ui_flush_rows(int s, int y0, int y1)
{
	if (y0 < 0) y0 = 0;
	if (y1 > 192) y1 = 192;
	const uint32_t *src = (const uint32_t *)&shp(s)[y0 * 256];
	volatile uint32_t *dst = s == UI_TOP ? (volatile uint32_t *)HWP(0x06000000) + y0 * 128
	                                     : (volatile uint32_t *)HWP(0x06200000) + y0 * 64;
	for (int y = y0; y < y1; y++) {
		for (int i = 0; i < 64; i++) dst[i] = src[i];
		src += 64;
		dst += s == UI_TOP ? 128 : 64;
	}
}

void ui_flush(int s) { ui_flush_rows(s, 0, 192); }
