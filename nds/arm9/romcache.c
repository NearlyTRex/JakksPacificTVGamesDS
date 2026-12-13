// license:GPL-2.0+
// copyright-holders:Team Europe
/*
 * ROM page cache: 4KB pages (2048 words), deflate-compressed, CLOCK replacement.
 * The guest address space (4M words = 2048 virtual pages) is mapped onto the ROM's
 * pages according to the game's memory map (mirrors, zero fill, external RAM).
 * Compressed pages come from RAM (whole game blob loaded) or are streamed from storage.
 */
#include <stdint.h>
#include <string.h>
#include "../../core/spg.h"
#include "../common/inflate.h"
#include "../common/ipc.h"
#include "storage.h"
#include "romcache.h"
#ifndef FORCE_STREAM
#define FORCE_STREAM 0
#endif

#define PAGE_BYTES 4096
#define MAXROMPAGES 2048

const uint16_t *rom_pages[ROM_NPAGES] DTCM_BSS;   /* hot: looked up on every ROM access */
static uint16_t page_slot[MAXROMPAGES];          /* rom page -> slot + 1 (0 = not resident) */
static const uint32_t *entries;                  /* per rom page: offset << 1 | raw */
static const uint8_t *blob;                      /* game blob in RAM (or 0: streamed) */
static uint32_t blob_off, blob_len;              /* location in storage when streamed */
static uint32_t nrom;                            /* rom pages */
static uint32_t vmask;                           /* virtual page -> rom page mask */
static uint32_t extram_first;                    /* first virtual page of external RAM (or 2048) */
static uint16_t *extram;
static const game_t *pgame;                     /* for its ROM patches */
static void patch_page(uint32_t rp, void *dst) { if (pgame->patch) game_patch(pgame, rp * (PAGE_BYTES / 2), (uint16_t *)dst, PAGE_BYTES / 2); }
static int page_patched(uint32_t rp)
{
	if (pgame->patch) for (const uint32_t *q = pgame->patch; q[0] || q[1]; q += 2) if (q[0] / (PAGE_BYTES / 2) == rp) return 1;
	return 0;
}
static uint8_t *slots;
static uint16_t *slot_page;                      /* rom page + 1, 0 = free */
static uint32_t nslots, hand;
static uint8_t zero_page[PAGE_BYTES] __attribute__((aligned(32)));
static uint8_t stream_buf[PAGE_BYTES + 512] __attribute__((aligned(32)));
romcache_stats_t rc_stats;
/* where streamed pages come from: our own .nds (archive) or a ROM image file */
static int (*src_read)(uint32_t off, void *dst, uint32_t len) = storage_read;

extern void dc_clean_range(const void *p, uint32_t len);

void romcache_init(uint8_t *mem, uint32_t memlen)
{
	slot_page = (uint16_t *)mem;
	uint32_t hdr = 4096;
	slots = mem + hdr;
	nslots = (memlen - hdr) / PAGE_BYTES;
	if (nslots > 2048) nslots = 2048;
	rc_stats.slots = nslots;
}

static inline void map_vp(uint32_t vp, const uint16_t *p) { rom_pages[vp] = p; IPC->rom_pages7[vp] = p; }

/* (un)map every virtual alias of a rom page */
static void map_rp(uint32_t rp, const uint16_t *p, int arm7_too)
{
	for (uint32_t vp = rp; vp < extram_first; vp += vmask + 1) {
		rom_pages[vp] = p;
		if (arm7_too) IPC->rom_pages7[vp] = p;
	}
}

uint32_t raw_file_words;   /* set by the caller: >0 = the game is a plain ROM image file (handle 3) */
void romcache_set_game(const game_t *g, const uint8_t *blob_ram, uint32_t boff, uint32_t blen, uint16_t *xram)
{
	static uint32_t ent_copy[MAXROMPAGES];
	const uint32_t *hdr = (const uint32_t *)blob_ram;
	src_read = storage_read;
	pgame = g;
	if (raw_file_words) {
		/* plain ROM image file: every page raw, at its natural offset */
		nrom = (raw_file_words * 2 + PAGE_BYTES - 1) / PAGE_BYTES;
		if (nrom > MAXROMPAGES) nrom = MAXROMPAGES;
		for (uint32_t i = 0; i < nrom; i++) ent_copy[i] = ((i * PAGE_BYTES) << 1) | 1;
		entries = ent_copy;
		blob = 0;
		src_read = storage_rom_read;
		boff = 0; blen = raw_file_words * 2;
	} else
	if (blob_ram) {
		blob = blob_ram;
		nrom = hdr[1];
		entries = hdr + 4;
	} else {
		/* streamed: keep the page table in RAM */
		uint32_t h[4];
		storage_read(boff, h, 16);
		nrom = h[1] > MAXROMPAGES ? MAXROMPAGES : h[1];
		storage_read(boff + 16, ent_copy, nrom * 4);
		entries = ent_copy;
		blob = 0;
	}
	blob_off = boff; blob_len = blen;
	switch (g->map) {
	case MAP_1M: vmask = 511; break;
	case MAP_2M: case MAP_MK: vmask = 1023; break;
	default: vmask = 2047; break;
	}
	/* GameKeys mirror a smaller ROM through the whole map */
	if (g->mirror && nrom && !(nrom & (nrom - 1)) && nrom - 1 < vmask) vmask = nrom - 1;
	extram = xram;
	extram_first = (g->map == MAP_HMBB || g->map == MAP_MK) ? 1984 : 2048;

	memset(slot_page, 0, 4096);
	memset(page_slot, 0, sizeof(page_slot));
	hand = 0;
	rc_stats.major = rc_stats.minor = rc_stats.evictions = 0;
	for (uint32_t vp = 0; vp < ROM_NPAGES; vp++) {
		const uint16_t *p = 0;
		uint32_t rp = vp & vmask;
		if (vp >= extram_first) p = (const uint16_t *)((uint8_t *)extram + (vp - extram_first) * PAGE_BYTES);
		else if (rp >= nrom) p = (const uint16_t *)zero_page;
		else if (blob && (entries[rp] & 1) && !page_patched(rp)) p = (const uint16_t *)(blob + (entries[rp] >> 1));   /* raw page in RAM */
		map_vp(vp, p);
	}
}

static uint32_t pick_victim(void)
{
	for (;;) {
		uint32_t s = hand;
		hand = (hand + 1 == nslots) ? 0 : hand + 1;
		uint32_t pg = slot_page[s];
		if (!pg) return s;
		pg--;
		int referenced = 0, ref7 = 0;
		for (uint32_t vp = pg; vp < extram_first; vp += vmask + 1) {
			if (rom_pages[vp]) referenced = 1;
			uint32_t m = 1u << (vp & 31);
			if (IPC->ref7[vp >> 5] & m) { ref7 = 1; IPC->ref7[vp >> 5] &= ~m; }
		}
		if (ref7) continue;          /* the sound mixer is using it: second chance */
		if (referenced) {
			/* referenced since last sweep: give a second chance by soft-unmapping (ARM9 side only) */
			map_rp(pg, 0, 0);
			continue;
		}
		/* evict */
		page_slot[pg] = 0;
		map_rp(pg, 0, 1);
		slot_page[s] = 0;
		rc_stats.evictions++;
		return s;
	}
}

static void load_page_raw(uint32_t rp, uint8_t *dst);
static void load_page(uint32_t rp, uint8_t *dst) { load_page_raw(rp, dst); patch_page(rp, dst); }
static void load_page_raw(uint32_t rp, uint8_t *dst)
{
	uint32_t e = entries[rp];
	if (blob) {
		if (e & 1) memcpy(dst, blob + (e >> 1), PAGE_BYTES);    /* raw page (faulted in only when patched) */
		else inflate_raw(blob + (e >> 1), PAGE_BYTES * 2, dst, PAGE_BYTES);
		return;
	}
	uint32_t start = e >> 1;
	uint32_t end = (rp + 1 < nrom) ? (entries[rp + 1] >> 1) : blob_len;
	uint32_t len = end - start;
	if (e & 1) { src_read(blob_off + start, dst, PAGE_BYTES); return; }
	if (len > sizeof(stream_buf)) len = sizeof(stream_buf);
	src_read(blob_off + start, stream_buf, len);
	inflate_raw(stream_buf, len, dst, PAGE_BYTES);
	rc_stats.streamed++;
}

uint16_t rom_miss(uint32_t a)
{
	uint32_t vp = (a >> ROM_PAGE_SHIFT) & (ROM_NPAGES - 1);
	uint32_t rp = vp & vmask;
	if (vp >= extram_first || rp >= nrom) return 0;     /* (always mapped) */
	if (page_slot[rp]) {
		/* minor fault: still resident */
		map_rp(rp, (const uint16_t *)(slots + (page_slot[rp] - 1) * PAGE_BYTES), 0);
		rc_stats.minor++;
	} else {
		uint32_t s = pick_victim();
		uint8_t *dst = slots + s * PAGE_BYTES;
		load_page(rp, dst);
		dc_clean_range(dst, PAGE_BYTES);
		slot_page[s] = rp + 1;
		page_slot[rp] = s + 1;
		map_rp(rp, (const uint16_t *)dst, 1);
		rc_stats.major++;
	}
	return rom_pages[vp][a & ((1 << ROM_PAGE_SHIFT) - 1)];
}

/* whole ROM decompressed into RAM up front (needs a slot per page): no faults while playing.
   tmp: scratch for reading the compressed data in big chunks. */
int romcache_preload(uint8_t *tmp, uint32_t tmplen, void (*progress)(int pct))
{
	if (nslots < nrom || blob) return 0;
	uint32_t win_off = 0, win_len = 0;              /* blob bytes [win_off, win_off + win_len) are in tmp */
	for (uint32_t rp = 0; rp < nrom; rp++) {
		uint32_t e = entries[rp];
		uint32_t start = e >> 1;
		uint32_t end = (rp + 1 < nrom) ? (entries[rp + 1] >> 1) : blob_len;
		uint32_t len = (e & 1) ? PAGE_BYTES : end - start;
		if (start < win_off || start + len > win_off + win_len) {
			win_off = start & ~511u;
			win_len = tmplen;
			if (win_off + win_len > blob_len) win_len = blob_len - win_off;
			if (!src_read(blob_off + win_off, tmp, win_len)) return 0;
		}
		uint8_t *dst = slots + rp * PAGE_BYTES;
		if (e & 1) memcpy(dst, tmp + (start - win_off), PAGE_BYTES);
		else inflate_raw(tmp + (start - win_off), len, dst, PAGE_BYTES);
		patch_page(rp, dst);
		slot_page[rp] = rp + 1;
		page_slot[rp] = rp + 1;
		map_rp(rp, (const uint16_t *)dst, 1);
		if (progress && !(rp & 15)) progress(rp * 100 / nrom);
	}
	dc_clean_range(slots, nrom * PAGE_BYTES);
	hand = 0;
	return 1;
}
uint32_t romcache_rom_pages(void) { return nrom; }

/* get a pointer to a (virtual) page, faulting it in */
const uint16_t *rom_page_ptr(uint32_t vp)
{
	vp &= ROM_NPAGES - 1;
	if (!rom_pages[vp]) rom_miss(vp << ROM_PAGE_SHIFT);
	return rom_pages[vp];
}

/* map pages the ARM7 asked for (audio samples) */
void romcache_service_arm7(void)
{
	uint32_t r = IPC->miss_rd;
	while (r != IPC->miss_wr) {
		uint32_t vp = IPC->miss_req[r & 15] & (ROM_NPAGES - 1);
		r++;
		const uint16_t *p = rom_page_ptr(vp);
		IPC->rom_pages7[vp] = p;
	}
	IPC->miss_rd = r;
}

/* fault in the pages around a sample address before the ARM7 starts playing it */
void romcache_prefetch(uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x4000) return;
	uint32_t vp = a >> ROM_PAGE_SHIFT;
	for (int i = 0; i < 2; i++, vp++) {
		vp &= ROM_NPAGES - 1;
		const uint16_t *p = rom_pages[vp] ? rom_pages[vp] : rom_page_ptr(vp);
		IPC->rom_pages7[vp] = p;
	}
}

#if FORCE_STREAM
int romcache_selftest(const uint8_t *ram_blob)
{
	static uint8_t a[PAGE_BYTES], b[PAGE_BYTES];
	int bad = 0;
	for (uint32_t rp = 0; rp < nrom; rp++) {
		load_page(rp, a);
		const uint8_t *keep = blob; blob = ram_blob; load_page(rp, b); blob = keep;
		if (memcmp(a, b, PAGE_BYTES)) { if (!bad) rc_stats.evictions = rp; bad++; }
	}
	return bad;
}
#endif


