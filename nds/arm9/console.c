// license:GPL-2.0+
// copyright-holders:Team Europe
/* Tiny text console on the sub screen (BG0, 32x24, 4bpp font in VRAM H) */
#include <stdint.h>
#include <stdarg.h>
#include "../common/regs.h"
#include "console.h"

extern const uint8_t font8x8[96][8];
static volatile uint16_t *map = (volatile uint16_t *)0x06200000 + 0x1000 / 2 * 0; /* set in init */
static int cx, cy;
static volatile uint16_t *bar;

void con_init(void)
{
	VRAMCNT_H = 0x81;                   /* H -> sub BG 0x06200000 */
	SUB_DISPCNT = 0x10000 | (1 << 8) | (1 << 9);   /* mode 0, display on, BG0 (text) + BG1 (bars) */
	SUB_BG0CNT = (0 << 2) | (4 << 8);   /* tiles at +0, map base 4*2KB = 0x2000 */
	*(volatile uint16_t *)0x0400100A = 1 | (0 << 2) | (5 << 8);   /* BG1: prio 1, map at 0x2800 */
	bar = (volatile uint16_t *)(0x06200000 + 0x2800);
	map = (volatile uint16_t *)(0x06200000 + 0x2000);
	volatile uint32_t *tiles = (volatile uint32_t *)0x06200000;
	for (int c = 0; c < 96; c++)
		for (int y = 0; y < 8; y++) {
			uint32_t row = 0;
			for (int x = 0; x < 8; x++) if (font8x8[c][y] & (1 << x)) row |= 1u << (x * 4);
			tiles[c * 8 + y] = row;
		}
	for (int y = 0; y < 8; y++) tiles[96 * 8 + y] = 0x11111111;   /* solid tile for bars */
	for (int i = 0; i < 32 * 24; i++) bar[i] = 0;
	SUB_BG_PALETTE[0] = 0x0000;
	SUB_BG_PALETTE[1] = 0x7fff;
	SUB_BG_PALETTE[16 + 1] = 0x03ff;   /* palette 1: yellow */
	SUB_BG_PALETTE[32 + 1] = 0x5ef7;   /* palette 2: grey */
	SUB_BG_PALETTE[48 + 1] = 0x7e10;   /* palette 3: light blue */
	SUB_BG_PALETTE[64 + 1] = 0x4a52;   /* palette 4: dark grey */
	SUB_BG_PALETTE[80 + 1] = 0x5000 | (8 << 5) | 4;   /* palette 5: selection bar (dark blue) */
	SUB_BG_PALETTE[96 + 1] = 0x001f;   /* palette 6: red */
	SUB_BG_PALETTE[112 + 1] = 0x03e0;  /* palette 7: green */
	con_clear();
}

void con_clear(void)
{
	for (int i = 0; i < 32 * 24; i++) map[i] = 0;
	cx = cy = 0;
}

void con_goto(int x, int y) { cx = x; cy = y; }

/* background bar for row y (pal 0 = none) */
void con_bar(int y, int pal)
{
	for (int x = 0; x < 32; x++) bar[y * 32 + x] = pal ? (96 | (pal << 12)) : 0;
}
void con_clear_bars(void) { for (int i = 0; i < 32 * 24; i++) bar[i] = 0; }

static int con_pal;
void con_color(int p) { con_pal = p; }

void con_putc(char c)
{
	if (c == '\n') { cx = 0; cy++; }
	else {
		if (cx >= 32) { cx = 0; cy++; }
		if (cy >= 24) cy = 0;
		int t = (c >= 32 && c < 128) ? c - 32 : 0;
		map[cy * 32 + cx] = t | (con_pal << 12);
		cx++;
	}
}

void con_puts(const char *s) { while (*s) con_putc(*s++); }

static void put_uint(uint32_t v, int base, int width, char pad)
{
	char buf[12]; int n = 0;
	do { int d = v % base; buf[n++] = d < 10 ? '0' + d : 'A' + d - 10; v /= base; } while (v);
	while (n < width) buf[n++] = pad;
	while (n) con_putc(buf[--n]);
}

void con_printf(const char *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	while (*fmt) {
		char c = *fmt++;
		if (c != '%') { con_putc(c); continue; }
		char pad = ' '; int width = 0, left = 0;
		if (*fmt == '-') { left = 1; fmt++; }
		if (*fmt == '0') { pad = '0'; fmt++; }
		while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
		c = *fmt++;
		switch (c) {
		case 'd': { int v = va_arg(ap, int); if (v < 0) { con_putc('-'); v = -v; } if (left) { char b[12]; int k = 0; unsigned u = v; do { b[k++] = '0' + u % 10; u /= 10; } while (u); int w = k; while (k) con_putc(b[--k]); while (w++ < width) con_putc(' '); } else put_uint(v, 10, width, pad); break; }
		case 'u': put_uint(va_arg(ap, unsigned), 10, width, pad); break;
		case 'x': case 'X': put_uint(va_arg(ap, unsigned), 16, width, pad); break;
		case 's': con_puts(va_arg(ap, const char *)); break;
		case 'c': con_putc(va_arg(ap, int)); break;
		default: con_putc(c); break;
		}
	}
	va_end(ap);
}
