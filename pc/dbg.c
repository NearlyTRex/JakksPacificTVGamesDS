// license:GPL-2.0+
// copyright-holders:Team Europe
#include <stdio.h>
#include "../core/spg.h"
void sprdbg(void) {
	uint32_t gfx = 0x40 * spg.vregs[0x22];
	int shown = 0;
	for (int n = 0; n < 256 && shown < 400; n++) {
		uint16_t *s = &spgv.vram[0x400 + 4*n];
		if (!s[0]) continue;
		uint16_t attr = s[3];
		int w = 8 << ((attr>>4)&3), h = 8 << ((attr>>6)&3);
		uint32_t nc = ((attr&3)+1)<<1;
		uint32_t po = (attr & 0x0f00) >> 4; po >>= nc; po <<= nc;
		uint32_t words = nc*w*h/16, addr = gfx + words*s[0];
		int hist[256] = {0};
		uint32_t m = addr, bits=0, nbits=0;
		for (int i = 0; i < w*h; i++) { bits <<= nc; if (nbits < nc) { uint16_t b = spg_mem_read(m++); b=(b<<8)|(b>>8); bits |= b << (nc-nbits); nbits += 16; } nbits -= nc; hist[bits>>16]++; bits &= 0xffff; }
		printf("spr %3d tile %04x x %d y %d attr %04x nc %d po %3d pal0 %04x | ", n, s[0], (int16_t)s[1], (int16_t)s[2], attr, nc, po, spgv.vram[0x300+po]);
		for (int v = 0; v < (1<<nc); v++) if (hist[v]) printf("%d:%d(%c) ", v, hist[v], (spgv.vram[0x300+((po+v)&255)]&0x8000)?'T':'o');
		printf("\n"); shown++;
	}
}
void bgdbg(void) {
	for (int i = 0; i < 256; i++) printf("%04x%c", spgv.vram[0x300 + i], (i & 15) == 15 ? '\n' : ' ');
	printf("sprctl %04x\n", spg.vregs[0x42]);
	for (int l = 0; l < 2; l++) {
		uint16_t *r = &spg.vregs[l ? 0x18 : 0x12];
		printf("layer %d attr %04x ctrl %04x tmap %04x amap %04x seg %04x scroll %d,%d\n", l, r[0], r[1], r[2], r[3], spg.vregs[l?0x21:0x20], spg.vregs[l?0x16:0x10], spg.vregs[l?0x17:0x11]);
	}
	uint16_t *r = &spg.vregs[0x18];
	uint32_t attr = r[0], nc = ((attr&3)+1)*2, gfx = spg.vregs[0x21]*0x40;
	for (int cy = 2; cy < 8; cy++) {
		for (int cx = 14; cx < 26; cx++) {
			uint32_t i = cy*64+cx;
			uint32_t tile = spg_mem_read(r[2]+i);
			uint16_t ex = spg_mem_read(r[3]+i/2); ex = (cx&1)?(ex>>8):(ex&0xff);
			uint32_t po = (ex & 0xf) << 4; po >>= nc; po <<= nc;
			int t = 0, o = 0;
			if (tile) { uint32_t m = gfx + nc*4*tile, bits=0, nbits=0; for (int k=0;k<64;k++){ bits<<=nc; if(nbits<nc){uint16_t b=spg_mem_read(m++); b=(b<<8)|(b>>8); bits|=b<<(nc-nbits); nbits+=16;} nbits-=nc; if (spgv.vram[0x300+((po+(bits>>16))&255)]&0x8000) t++; else o++; bits&=0xffff; } }
			printf("%04x/%02x/%2d:%2d ", tile, ex, t, o);
		}
		printf("\n");
	}
}
void bgdbg1(void) {
	uint16_t *r = &spg.vregs[0x12];
	uint32_t attr = r[0], nc = ((attr&3)+1)*2, gfx = spg.vregs[0x20]*0x40;
	uint32_t po = (attr & 0xf00) >> 4; po >>= nc; po <<= nc;
	int sx = spg.vregs[0x10], sy = spg.vregs[0x11];
	printf("page1 attr %04x scroll %d %d po %d\n", attr, sx, sy, po);
	for (int yy = 0; yy < 80; yy += 8) {
		for (int xx = 40; xx < 260; xx += 8) {
			int mx = ((xx + sx) & 511) / 8, my = ((yy + sy) & 255) / 8;
			uint32_t tile = spg_mem_read(r[2] + my*64 + mx);
			int t=0,o=0;
			if (tile) { uint32_t m = gfx + nc*4*tile, bits=0,nbits=0; for (int k=0;k<64;k++){ bits<<=nc; if(nbits<nc){uint16_t b=spg_mem_read(m++); b=(b<<8)|(b>>8); bits|=b<<(nc-nbits); nbits+=16;} nbits-=nc; if (spgv.vram[0x300+((po+(bits>>16))&255)]&0x8000) t++; else o++; bits&=0xffff; } }
			printf("%c", !tile ? '.' : (o==64 ? '#' : (t==64 ? 't' : '+')));
		}
		printf("\n");
	}
}
#include "../core/spg_audio.h"
void spudbg(spu_t *s) {
	for (int c = 0; c < 16; c++) if (s->ctrl[15] & (1<<c))
		printf("ch%d mode %04x phase %x%04x pv %04x env0 %04x edd %02x envmode %d ramp %d\n", c, s->regs[c*16+1], s->phase[c*16], s->phase[c*16+4], s->regs[c*16+3], s->regs[c*16+4], s->regs[c*16+5]&0x7f, (s->ctrl[21]>>c)&1, (s->ctrl[10]>>c)&1);
}
