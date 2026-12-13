// license:GPL-2.0+
// copyright-holders:Team Europe
/* Compact table-driven raw DEFLATE decoder (RFC 1951), no allocations.
 * Written for spgds; public domain / GPL-compatible. */
#include <stdint.h>
#include <string.h>
#include "inflate.h"

#define FAST_BITS 10
#define DFAST_BITS 8

typedef struct {
	uint16_t fast[1 << FAST_BITS];   /* (sym << 4) | len, 0 = slow path */
	uint16_t count[16];
	uint16_t symbol[288];
	uint16_t first_code[16], first_index[16];
	int maxlen;
} huff_t;

typedef struct {
	const uint8_t *src, *src_end;
	uint32_t bitbuf;
	int bitcnt;
} bits_t;

static huff_t lit_tab, dist_tab;
static huff_t fixed_lit, fixed_dist;
static int fixed_built;

static const uint16_t len_base[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const uint8_t len_extra[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t dist_base[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint8_t dist_extra[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static inline void need(bits_t *b, int n)
{
	while (b->bitcnt < n) {
		uint32_t v = b->src < b->src_end ? *b->src++ : 0;
		b->bitbuf |= v << b->bitcnt;
		b->bitcnt += 8;
	}
}

static inline uint32_t getbits(bits_t *b, int n)
{
	if (!n) return 0;
	need(b, n);
	uint32_t v = b->bitbuf & ((1u << n) - 1);
	b->bitbuf >>= n;
	b->bitcnt -= n;
	return v;
}

static inline uint32_t rev(uint32_t v, int n)
{
	uint32_t r = 0;
	for (int i = 0; i < n; i++) { r = (r << 1) | (v & 1); v >>= 1; }
	return r;
}

static int build(huff_t *h, const uint8_t *lens, int n, int fastbits)
{
	memset(h->count, 0, sizeof(h->count));
	for (int i = 0; i < n; i++) h->count[lens[i]]++;
	h->count[0] = 0;
	uint16_t offs[16];
	int code = 0, idx = 0;
	h->maxlen = 0;
	for (int l = 1; l < 16; l++) {
		h->first_code[l] = code;
		h->first_index[l] = idx;
		offs[l] = idx;
		idx += h->count[l];
		code = (code + h->count[l]) << 1;
		if (h->count[l]) h->maxlen = l;
	}
	for (int i = 0; i < n; i++) if (lens[i]) h->symbol[offs[lens[i]]++] = i;
	memset(h->fast, 0, sizeof(uint16_t) << fastbits);
	/* fill fast table */
	code = 0;
	for (int l = 1; l <= fastbits; l++) {
		int fc = h->first_code[l];
		for (int k = 0; k < h->count[l]; k++) {
			int sym = h->symbol[h->first_index[l] + k];
			uint32_t r = rev(fc + k, l);
			for (uint32_t j = r; j < (1u << fastbits); j += 1u << l)
				h->fast[j] = (sym << 4) | l;
		}
	}
	return 0;
}

static inline int decode(bits_t *b, const huff_t *h, int fastbits)
{
	need(b, 16);
	uint16_t e = h->fast[b->bitbuf & ((1u << fastbits) - 1)];
	if (e) {
		int l = e & 15;
		b->bitbuf >>= l; b->bitcnt -= l;
		return e >> 4;
	}
	/* slow canonical decode */
	int code = 0;
	for (int l = 1; l <= 15; l++) {
		code |= b->bitbuf & 1;
		b->bitbuf >>= 1; b->bitcnt--;
		int c = code - h->first_code[l];
		if (c < h->count[l]) return h->symbol[h->first_index[l] + c];
		code <<= 1;
	}
	return -1;
}

static void build_fixed(void)
{
	uint8_t l[288];
	int i;
	for (i = 0; i < 144; i++) l[i] = 8;
	for (; i < 256; i++) l[i] = 9;
	for (; i < 280; i++) l[i] = 7;
	for (; i < 288; i++) l[i] = 8;
	build(&fixed_lit, l, 288, FAST_BITS);
	for (i = 0; i < 30; i++) l[i] = 5;
	build(&fixed_dist, l, 30, DFAST_BITS);
	fixed_built = 1;
}

static int inflate_block(bits_t *b, uint8_t *out, int pos, int out_len, const huff_t *lt, const huff_t *dt)
{
	for (;;) {
		int sym = decode(b, lt, FAST_BITS);
		if (sym < 256) {
			if (sym < 0 || pos >= out_len) return -1;
			out[pos++] = sym;
		} else if (sym == 256) {
			return pos;
		} else {
			sym -= 257;
			if (sym >= 29) return -1;
			int len = len_base[sym] + getbits(b, len_extra[sym]);
			int ds = decode(b, dt, DFAST_BITS);
			if (ds < 0 || ds >= 30) return -1;
			int dist = dist_base[ds] + getbits(b, dist_extra[ds]);
			if (dist > pos || pos + len > out_len) return -1;
			uint8_t *d = out + pos, *s = d - dist;
			pos += len;
			while (len--) *d++ = *s++;
		}
	}
}

int inflate_raw(const uint8_t *src, int src_len, uint8_t *out, int out_len)
{
	bits_t b = { src, src + src_len, 0, 0 };
	int pos = 0, final;
	if (!fixed_built) build_fixed();
	do {
		final = getbits(&b, 1);
		int type = getbits(&b, 2);
		if (type == 0) {
			/* stored */
			b.bitbuf >>= b.bitcnt & 7; b.bitcnt &= ~7;
			int len = getbits(&b, 16);
			getbits(&b, 16);
			while (len--) { if (pos >= out_len) return -1; out[pos++] = getbits(&b, 8); }
		} else if (type == 1) {
			pos = inflate_block(&b, out, pos, out_len, &fixed_lit, &fixed_dist);
		} else if (type == 2) {
			static const uint8_t order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
			int hlit = getbits(&b, 5) + 257, hdist = getbits(&b, 5) + 1, hclen = getbits(&b, 4) + 4;
			uint8_t cl[19] = { 0 }, lens[320];
			for (int i = 0; i < hclen; i++) cl[order[i]] = getbits(&b, 3);
			huff_t *ct = &dist_tab; /* reuse as code-length table */
			build(ct, cl, 19, DFAST_BITS);
			int n = 0;
			while (n < hlit + hdist) {
				int sym = decode(&b, ct, DFAST_BITS);
				if (sym < 16) lens[n++] = sym;
				else if (sym == 16) { if (!n) return -1; int r = 3 + getbits(&b, 2); uint8_t p = lens[n - 1]; while (r--) lens[n++] = p; }
				else if (sym == 17) { int r = 3 + getbits(&b, 3); while (r--) lens[n++] = 0; }
				else if (sym == 18) { int r = 11 + getbits(&b, 7); while (r--) lens[n++] = 0; }
				else return -1;
			}
			build(&lit_tab, lens, hlit, FAST_BITS);
			build(&dist_tab, lens + hlit, hdist, DFAST_BITS);
			pos = inflate_block(&b, out, pos, out_len, &lit_tab, &dist_tab);
		} else return -1;
		if (pos < 0) return -1;
	} while (!final);
	return pos;
}
