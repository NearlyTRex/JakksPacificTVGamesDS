// license:GPL-2.0+
// copyright-holders:Team Europe
/* Builds the paged, deflate-compressed ROM blob for the DS build.
 * blob: "SPGR" u32 npages, u32 page_bytes, u32 rom_bytes, u32 entry[npages] (offset<<1 | raw), data... */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <zlib.h>
#include "../common/inflate.h"
#define PAGE 4096
int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "romcompress in.bin out.blob [pin_from_word_addr_hex]\n"); return 1; }
	FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
	uint8_t *rom = malloc(sz); if (fread(rom, 1, sz, f) != (size_t)sz) return 1; fclose(f);
	long pin_from = argc > 3 ? strtol(argv[3], 0, 16) * 2 : sz;
	int np = sz / PAGE;
	uint8_t *out = malloc(sz * 2 + 65536);
	uint32_t hdr = 16 + 4 * np;
	uint32_t pos = hdr;
	uint32_t *ent = calloc(np, 4);
	int nraw = 0; long craw = 0, ccomp = 0;
	for (int i = 0; i < np; i++) {
		uint8_t *p = rom + (long)i * PAGE;
		uint8_t buf[PAGE * 2];
		z_stream zs; memset(&zs, 0, sizeof zs);
		deflateInit2(&zs, 9, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY);
		zs.next_in = p; zs.avail_in = PAGE; zs.next_out = buf; zs.avail_out = sizeof buf;
		deflate(&zs, Z_FINISH);
		int clen = sizeof buf - zs.avail_out;
		deflateEnd(&zs);
		int raw = ((long)i * PAGE >= pin_from) || clen >= PAGE * 92 / 100;
		if (raw) {
			pos = (pos + 3) & ~3;
			ent[i] = (pos << 1) | 1;
			memcpy(out + pos, p, PAGE); pos += PAGE; nraw++; craw += PAGE;
		} else {
			/* verify with our own decoder */
			uint8_t chk[PAGE];
			int r = inflate_raw(buf, clen, chk, PAGE);
			if (r != PAGE || memcmp(chk, p, PAGE)) { fprintf(stderr, "inflate verify failed page %d (%d)\n", i, r); return 1; }
			ent[i] = pos << 1;
			memcpy(out + pos, buf, clen); pos += clen; ccomp += clen;
		}
	}
	pos = (pos + 3) & ~3;
	memcpy(out, "SPGR", 4);
	uint32_t v = np; memcpy(out + 4, &v, 4);
	v = PAGE; memcpy(out + 8, &v, 4);
	v = sz; memcpy(out + 12, &v, 4);
	memcpy(out + 16, ent, 4 * np);
	FILE *o = fopen(argv[2], "wb"); fwrite(out, 1, pos, o); fclose(o);
	fprintf(stderr, "%d pages: %d raw (%ld KB), compressed %ld KB, blob %u KB\n", np, nraw, craw / 1024, ccomp / 1024, pos / 1024);
	return 0;
}
