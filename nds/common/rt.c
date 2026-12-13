// license:GPL-2.0+
// copyright-holders:Team Europe
/* Minimal freestanding runtime (memcpy, memset, division helpers) */
#include <stdint.h>
#include <stddef.h>

void *memcpy(void *d, const void *s, size_t n)
{
	uint8_t *dp = d; const uint8_t *sp = s;
	if ((((uintptr_t)dp | (uintptr_t)sp) & 3) == 0) {
		while (n >= 16) {
			uint32_t a = ((const uint32_t *)sp)[0], b = ((const uint32_t *)sp)[1];
			uint32_t c = ((const uint32_t *)sp)[2], e = ((const uint32_t *)sp)[3];
			((uint32_t *)dp)[0] = a; ((uint32_t *)dp)[1] = b; ((uint32_t *)dp)[2] = c; ((uint32_t *)dp)[3] = e;
			dp += 16; sp += 16; n -= 16;
		}
		while (n >= 4) { *(uint32_t *)dp = *(const uint32_t *)sp; dp += 4; sp += 4; n -= 4; }
	} else if ((((uintptr_t)dp | (uintptr_t)sp) & 1) == 0) {
		while (n >= 2) { *(uint16_t *)dp = *(const uint16_t *)sp; dp += 2; sp += 2; n -= 2; }
	}
	while (n--) *dp++ = *sp++;
	return d;
}

void *memmove(void *d, const void *s, size_t n)
{
	uint8_t *dp = d; const uint8_t *sp = s;
	if (dp <= sp || dp >= sp + n) return memcpy(d, s, n);
	dp += n; sp += n;
	while (n--) *--dp = *--sp;
	return d;
}

void *memset(void *d, int c, size_t n)
{
	uint8_t *dp = d;
	uint32_t v = (uint8_t)c; v |= v << 8; v |= v << 16;
	while (n && ((uintptr_t)dp & 3)) { *dp++ = (uint8_t)c; n--; }
	while (n >= 16) { ((uint32_t *)dp)[0] = v; ((uint32_t *)dp)[1] = v; ((uint32_t *)dp)[2] = v; ((uint32_t *)dp)[3] = v; dp += 16; n -= 16; }
	while (n >= 4) { *(uint32_t *)dp = v; dp += 4; n -= 4; }
	while (n--) *dp++ = (uint8_t)c;
	return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a, *y = b;
	for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return x[i] - y[i];
	return 0;
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

void __aeabi_memcpy(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy4(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy8(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memmove(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memmove4(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memmove8(void *d, const void *s, size_t n) { memmove(d, s, n); }
void __aeabi_memset(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memset4(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memset8(void *d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memclr(void *d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr4(void *d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr8(void *d, size_t n) { memset(d, 0, n); }

static inline uint32_t udivmod(uint32_t n, uint32_t d, uint32_t *rem)
{
	if (d == 0) { *rem = n; return 0xffffffff; }
	uint32_t q = 0;
	if (n >= d) {
		int shift = __builtin_clz(d) - __builtin_clz(n);
		d <<= shift;
		for (int i = 0; i <= shift; i++) {
			q <<= 1;
			if (n >= d) { n -= d; q |= 1; }
			d >>= 1;
		}
	}
	*rem = n;
	return q;
}

uint32_t __aeabi_uidiv(uint32_t n, uint32_t d) { uint32_t r; return udivmod(n, d, &r); }
uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d) { uint32_t r; uint32_t q = udivmod(n, d, &r); return ((uint64_t)r << 32) | q; }
int32_t __aeabi_idiv(int32_t n, int32_t d)
{
	uint32_t r; int neg = (n < 0) ^ (d < 0);
	uint32_t q = udivmod(n < 0 ? -(uint32_t)n : (uint32_t)n, d < 0 ? -(uint32_t)d : (uint32_t)d, &r);
	return neg ? -(int32_t)q : (int32_t)q;
}
uint64_t __aeabi_idivmod(int32_t n, int32_t d)
{
	uint32_t r; int neg = (n < 0) ^ (d < 0);
	uint32_t q = udivmod(n < 0 ? -(uint32_t)n : (uint32_t)n, d < 0 ? -(uint32_t)d : (uint32_t)d, &r);
	int32_t qs = neg ? -(int32_t)q : (int32_t)q;
	int32_t rs = n < 0 ? -(int32_t)r : (int32_t)r;
	return ((uint64_t)(uint32_t)rs << 32) | (uint32_t)qs;
}

#ifndef ARM9
int __clzsi2(uint32_t x)
{
	int n = 0;
	if (!x) return 32;
	if (!(x & 0xffff0000u)) { n += 16; x <<= 16; }
	if (!(x & 0xff000000u)) { n += 8; x <<= 8; }
	if (!(x & 0xf0000000u)) { n += 4; x <<= 4; }
	if (!(x & 0xc0000000u)) { n += 2; x <<= 2; }
	if (!(x & 0x80000000u)) { n += 1; }
	return n;
}
#endif

int strncmp(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (a[i] != b[i]) return (uint8_t)a[i] - (uint8_t)b[i];
		if (!a[i]) return 0;
	}
	return 0;
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) ; return r; }
char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }
char *strncpy(char *d, const char *s, size_t n)
{
	size_t i = 0;
	for (; i < n && s[i]; i++) d[i] = s[i];
	for (; i < n; i++) d[i] = 0;
	return d;
}
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (uint8_t)*a - (uint8_t)*b; }
