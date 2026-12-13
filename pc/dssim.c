// license:GPL-2.0+
// copyright-holders:Team Europe
/* fake DS hardware memory for PC simulation of the DS video backend */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static uint8_t io[0x2000], pal[0x800], vram_bg[0x80000], vram_lcdc[0xA4000], oam[0x800], sub[0x20000];
void *fake_hw(uint32_t a)
{
	if (a >= 0x04000000 && a < 0x04002000) return io + (a - 0x04000000);
	if (a >= 0x04000000 && a < 0x05000000) return io + 0x1ff0;       /* fifo etc: dummy */
	if (a >= 0x05000000 && a < 0x05000800) return pal + (a - 0x05000000);
	if (a >= 0x06000000 && a < 0x06080000) return vram_bg + (a - 0x06000000);
	if (a >= 0x06200000 && a < 0x06220000) return sub + (a - 0x06200000);
	if (a >= 0x06800000 && a < 0x068A4000) return vram_lcdc + (a - 0x06800000);
	if (a >= 0x07000000 && a < 0x07000800) return oam + (a - 0x07000000);
	fprintf(stderr, "fake_hw: bad address %08x\n", a); exit(1);
}
uint32_t timer_read(void) { return 0; }
