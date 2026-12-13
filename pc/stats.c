// license:GPL-2.0+
// copyright-holders:Team Europe
/* video feature usage statistics, linked into the PC harness via vblank hook */
#include <stdio.h>
#include "../core/spg.h"
static unsigned long st_ctrl[2][0x400], st_attr[2][0x10000], st_spr[0x10000], st_fade[256], st_42[16], st_blend_tiles, st_frames;
static unsigned long st_sprcount_max, st_sprsize[16], st_irq36;
void stats_vblank(void)
{
	st_frames++;
	for (int p = 0; p < 2; p++) {
		uint16_t *r = &spg.vregs[p ? 0x18 : 0x12];
		st_ctrl[p][r[1] & 0x3ff]++;
		if (r[1] & 8) st_attr[p][r[0]]++;
	}
	int cnt = 0;
	if (spg.vregs[0x42] & 1)
	for (int n = 0; n < 256; n++) {
		uint16_t *s = &spgv.vram[0x400 + 4 * n];
		if (!s[0]) continue;
		{
			int w = 8 << ((s[3] >> 4) & 3), h = 8 << ((s[3] >> 6) & 3);
			int x = (int16_t)s[1], y = (int16_t)s[2];
			if (!(spg.vregs[0x42] & 2)) { x = 160 + x - w / 2; y = 128 - y - h / 2; }
			x &= 0x1ff; y &= 0x1ff; if (x >= 320) x -= 512; if (y >= 256) y -= 512;
			if (x + w <= 0 || x >= 320 || y + h <= 0 || y >= 240) continue;
		}
		cnt++;
		st_spr[s[3] & 0xf0f3]++;
		st_sprsize[(s[3] >> 4) & 15]++;
	}
	if (cnt > st_sprcount_max) st_sprcount_max = cnt;
	if (cnt > 100 && (st_frames % 50) == 0) fprintf(stderr, "frame %lu: %d sprites\n", st_frames, cnt);
	st_fade[spg.vregs[0x30] & 0xff]++;
	st_42[spg.vregs[0x42] & 15]++;
	if (spg.vregs[0x62] & 2) st_irq36++;
}
void stats_dump(void)
{
	fprintf(stderr, "frames %lu, max sprites %lu, scanline-irq-enabled frames %lu\n", st_frames, st_sprcount_max, st_irq36);
	for (int p = 0; p < 2; p++) {
		fprintf(stderr, "page%d ctrl:", p + 1);
		for (int i = 0; i < 0x400; i++) if (st_ctrl[p][i]) fprintf(stderr, " %03x:%lu", i, st_ctrl[p][i]);
		fprintf(stderr, "\npage%d attr:", p + 1);
		for (int i = 0; i < 0x10000; i++) if (st_attr[p][i]) fprintf(stderr, " %04x:%lu", i, st_attr[p][i]);
		fprintf(stderr, "\n");
	}
	fprintf(stderr, "sprite attr(masked f0f3):");
	for (int i = 0; i < 0x10000; i++) if (st_spr[i]) fprintf(stderr, " %04x:%lu", i, st_spr[i]);
	fprintf(stderr, "\nsprite sizes (hw):");
	for (int i = 0; i < 16; i++) if (st_sprsize[i]) fprintf(stderr, " %dx%d:%lu", 8 << (i & 3), 8 << (i >> 2), st_sprsize[i]);
	fprintf(stderr, "\nfade:");
	for (int i = 0; i < 256; i++) if (st_fade[i]) fprintf(stderr, " %02x:%lu", i, st_fade[i]);
	fprintf(stderr, "\nreg42:");
	for (int i = 0; i < 16; i++) if (st_42[i]) fprintf(stderr, " %x:%lu", i, st_42[i]);
	fprintf(stderr, "\n");
}
