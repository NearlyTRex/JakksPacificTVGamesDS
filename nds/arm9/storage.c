// license:GPL-2.0+
// copyright-holders:Team Europe
/*
 * Access to our own .nds file (which carries the game archive at its end).
 * 1) DLDI + FAT: the flashcart loader patched an SD driver into _io_dldi_stub;
 *    the file is found through argv or by scanning the card for our game code.
 * 2) Slot-1 card reads (commercial-style ROM reads; emulators, some carts).
 */
#include <stdint.h>
#include <string.h>
#include "../common/regs.h"
#include "storage.h"
#include "console.h"
#define DBG(...) do { (void)dbg_row; } while (0)
static int dbg_row;

/* ------------------------------------------------------------------ DLDI */

typedef struct {
	uint32_t magic;
	char     magic_str[8];
	uint8_t  version, driver_size, fix_flags, alloc_size;
	char     name[48];
	uint32_t data_start, data_end, glue_start, glue_end, got_start, got_end, bss_start, bss_end;
	char     io_type[4];
	uint32_t features;
	int (*startup)(void);
	int (*is_inserted)(void);
	int (*read_sectors)(uint32_t sector, uint32_t count, void *buf);
	int (*write_sectors)(uint32_t sector, uint32_t count, const void *buf);
	int (*clear_status)(void);
	int (*shutdown)(void);
} dldi_t;
extern dldi_t _io_dldi_stub;

storage_info_t storage_info;

/* ---------------------------------------------------------- block device */
/* DLDI (flashcarts) or the DSi SD slot, driven by the ARM7 (DSi mode) */
#include "../common/ipc.h"
extern void dc_clean_range(const void *p, uint32_t len), dc_flush_range(const void *p, uint32_t len), dc_invalidate_range(const void *p, uint32_t len);
extern int dsi_mode;
static int dldi_rd(uint32_t s, uint32_t n, void *b) { return _io_dldi_stub.read_sectors(s, n, b); }
static int dldi_wr(uint32_t s, uint32_t n, const void *b) { return _io_dldi_stub.write_sectors(s, n, b); }
static int sd_call(uint32_t cmd, uint32_t sect, uint32_t count, void *buf, uint32_t timeout)
{
	IPC->sd_sect = sect; IPC->sd_count = count; IPC->sd_buf = buf; IPC->sd_res = 0;
	IPC->sd_cmd = cmd;
	IPCSYNC = (1 << 14) | (1 << 13);              /* wake the ARM7 */
	for (uint32_t t = 0; IPC->sd_cmd; t++) {
		for (volatile int i = 0; i < 64; i++) ;
		if (timeout && t > timeout) return -1;
	}
	return IPC->sd_res;
}
static uint8_t sd_bounce[512] __attribute__((aligned(32)));
static int in_main_ram(const void *p) { return (uint32_t)p >= 0x02000000 && (uint32_t)p < 0x03000000; }
static int dsisd_io(uint32_t cmd, uint32_t s, uint32_t n, void *b)
{
	if (!in_main_ram(b) || ((uint32_t)b & 31)) {
		/* TCM buffers are invisible to the ARM7, unaligned ones share cache lines: one sector at a time through a bounce buffer */
		uint8_t *p = b;
		for (uint32_t k = 0; k < n; k++, p += 512) {
			if (cmd == 3) { memcpy(sd_bounce, p, 512); dc_clean_range(sd_bounce, 512); }
			else dc_flush_range(sd_bounce, 512);
			if (sd_call(cmd, s + k, 1, sd_bounce, 0) != 1) return 0;
			if (cmd == 2) { dc_invalidate_range(sd_bounce, 512); memcpy(p, sd_bounce, 512); }
		}
		return 1;
	}
	if (cmd == 3) dc_clean_range(b, n * 512); else dc_flush_range(b, n * 512);
	int ok = sd_call(cmd, s, n, b, 0) == 1;
	if (cmd == 2) dc_invalidate_range(b, n * 512);
	return ok;
}
static int dsisd_rd(uint32_t s, uint32_t n, void *b) { return dsisd_io(2, s, n, b); }
static int dsisd_wr(uint32_t s, uint32_t n, const void *b) { return dsisd_io(3, s, n, (void *)b); }
static int (*blk_rd)(uint32_t, uint32_t, void *) = dldi_rd;
static int (*blk_wr)(uint32_t, uint32_t, const void *) = dldi_wr;
static int blk_canwrite;

static uint8_t secbuf[512] __attribute__((aligned(32)));
static uint32_t secbuf_lba = 0xffffffff;

static int dev_read(uint32_t sector, uint32_t count, void *buf)
{
	if ((uint8_t *)buf == secbuf) secbuf_lba = 0xffffffff;
	return blk_rd(sector, count, buf);
}
static int read_sec(uint32_t lba)
{
	if (secbuf_lba == lba) return 1;
	if (!dev_read(lba, 1, secbuf)) return 0;
	secbuf_lba = lba;
	return 1;
}

/* ------------------------------------------------------------------- FAT */

static struct {
	uint32_t part_lba, fat_lba, data_lba, root_lba, root_secs, root_clus;
	uint32_t spc, clus_shift, nclus, fat_type;   /* 12/16/32 */
	uint32_t nfats, fatsz;
	uint32_t fat_cache_sec;
	uint8_t  fat_cache[512] __attribute__((aligned(32)));
} fs;

static uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static int fat_mount(void)
{
	if (!dev_read(0, 1, secbuf)) return 0;
	uint32_t lba = 0;
	if (!(secbuf[0] == 0xEB || secbuf[0] == 0xE9) || rd16(secbuf + 11) != 512) {
		/* MBR: first FAT partition */
		if (secbuf[510] != 0x55 || secbuf[511] != 0xAA) return 0;
		for (int i = 0; i < 4; i++) {
			const uint8_t *e = secbuf + 446 + 16 * i;
			uint8_t t = e[4];
			if (t == 0x01 || t == 0x04 || t == 0x06 || t == 0x0B || t == 0x0C || t == 0x0E) { lba = rd32(e + 8); break; }
		}
		if (!lba) return 0;
		if (!dev_read(lba, 1, secbuf)) return 0;
	}
	if (rd16(secbuf + 11) != 512) return 0;
	fs.part_lba = lba;
	fs.spc = secbuf[13];
	if (!fs.spc || (fs.spc & (fs.spc - 1))) return 0;
	fs.clus_shift = __builtin_ctz(fs.spc);
	uint32_t rsv = rd16(secbuf + 14), nfats = secbuf[16], rootent = rd16(secbuf + 17);
	uint32_t tot = rd16(secbuf + 19); if (!tot) tot = rd32(secbuf + 32);
	uint32_t fatsz = rd16(secbuf + 22); if (!fatsz) fatsz = rd32(secbuf + 36);
	fs.nfats = nfats; fs.fatsz = fatsz;
	fs.root_secs = (rootent * 32 + 511) / 512;
	fs.fat_lba = lba + rsv;
	fs.root_lba = fs.fat_lba + nfats * fatsz;
	fs.data_lba = fs.root_lba + fs.root_secs;
	fs.nclus = (tot - (fs.data_lba - lba)) >> fs.clus_shift;
	fs.fat_type = fs.nclus < 4085 ? 12 : fs.nclus < 65525 ? 16 : 32;
	fs.root_clus = fs.fat_type == 32 ? rd32(secbuf + 44) : 0;
	fs.fat_cache_sec = 0xffffffff;
	return 1;
}

static uint32_t fat_next(uint32_t c)
{
	uint32_t off, sec;
	if (fs.fat_type == 12) off = c + c / 2;
	else off = c * (fs.fat_type == 16 ? 2 : 4);
	sec = fs.fat_lba + off / 512;
	if (sec != fs.fat_cache_sec) { if (!dev_read(sec, 1, fs.fat_cache)) return 0x0fffffff; fs.fat_cache_sec = sec; }
	uint32_t o = off & 511;
	if (fs.fat_type == 12) {
		uint32_t lo = fs.fat_cache[o], hi;
		if (o == 511) {
			if (!dev_read(sec + 1, 1, fs.fat_cache)) return 0x0fffffff;
			fs.fat_cache_sec = sec + 1;
			hi = fs.fat_cache[0];
		} else hi = fs.fat_cache[o + 1];
		uint32_t v = lo | (hi << 8);
		v = (c & 1) ? v >> 4 : v & 0xfff;
		return v >= 0xff8 ? 0x0fffffff : v;
	}
	if (fs.fat_type == 16) { uint32_t v = rd16(fs.fat_cache + o); return v >= 0xfff8 ? 0x0fffffff : v; }
	uint32_t v = rd32(fs.fat_cache + o) & 0x0fffffff;
	return v >= 0x0ffffff8 ? 0x0fffffff : v;
}

static uint32_t clus_lba(uint32_t c) { return fs.data_lba + ((c - 2) << fs.clus_shift); }

/* directory iteration (cluster 0 = FAT12/16 root) */
typedef struct { uint32_t clus, sec_in, idx, lba; int root_fixed; } dir_it_t;
typedef struct { char name[256]; uint8_t attr; uint32_t clus, size; } dirent_t;

static void dir_open(dir_it_t *d, uint32_t clus)
{
	d->clus = clus; d->sec_in = 0; d->idx = 0;
	d->root_fixed = (clus == 0);
	d->lba = d->root_fixed ? fs.root_lba : clus_lba(clus);
}

static int dir_read(dir_it_t *d, dirent_t *e)
{
	static uint16_t lfn[260];
	int have_lfn = 0;
	for (;;) {
		if (d->idx == 16) {
			d->idx = 0; d->sec_in++;
			if (d->root_fixed) { if (d->sec_in >= fs.root_secs) return 0; }
			else if (d->sec_in == fs.spc) {
				d->sec_in = 0;
				d->clus = fat_next(d->clus);
				if (d->clus >= 0x0ffffff0 || d->clus < 2) return 0;
			}
		}
		uint32_t lba = (d->root_fixed ? fs.root_lba : clus_lba(d->clus)) + d->sec_in;
		if (!read_sec(lba)) return 0;
		d->lba = lba;
		const uint8_t *p = secbuf + 32 * d->idx++;
		if (p[0] == 0) return 0;
		if (p[0] == 0xE5) { have_lfn = 0; continue; }
		if (p[11] == 0x0F) {
			int seq = (p[0] & 0x1f) - 1;
			if (p[0] & 0x40) { memset(lfn, 0, sizeof(lfn)); have_lfn = 1; }
			if (seq < 0 || seq > 19) continue;
			static const uint8_t pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
			for (int k = 0; k < 13; k++) lfn[seq * 13 + k] = rd16(p + pos[k]);
			continue;
		}
		if (p[11] & 0x08) { have_lfn = 0; continue; }       /* volume label */
		if (have_lfn) {
			int k = 0;
			for (; k < 255 && lfn[k] && lfn[k] != 0xffff; k++) e->name[k] = lfn[k] < 128 ? (char)lfn[k] : '_';
			e->name[k] = 0;
		} else {
			int k = 0;
			for (int j = 0; j < 8 && p[j] != ' '; j++) e->name[k++] = p[j];
			if (p[8] != ' ') { e->name[k++] = '.'; for (int j = 8; j < 11 && p[j] != ' '; j++) e->name[k++] = p[j]; }
			e->name[k] = 0;
		}
		e->attr = p[11];
		e->clus = rd16(p + 26) | (fs.fat_type == 32 ? (uint32_t)rd16(p + 20) << 16 : 0);
		e->size = rd32(p + 28);
		return 1;
	}
}

static int ieq(const char *a, const char *b, int n)
{
	for (int i = 0; i < n; i++) {
		char x = a[i], y = b[i];
		if (x >= 'a' && x <= 'z') x -= 32;
		if (y >= 'a' && y <= 'z') y -= 32;
		if (x != y) return 0;
		if (!x) return 1;
	}
	return 1;
}

/* the opened file: cluster list */
static uint32_t *file_clus;
static uint32_t file_nclus, file_size;
static uint8_t *(*alloc_fn)(uint32_t);

static int file_open_entry(const dirent_t *e)
{
	uint32_t csize = 512u << fs.clus_shift;
	uint32_t n = (e->size + csize - 1) / csize;
	file_clus = (uint32_t *)alloc_fn(n * 4 + 4);
	if (!file_clus) return 0;
	uint32_t c = e->clus;
	for (uint32_t i = 0; i < n; i++) {
		if (c < 2 || c >= 0x0ffffff0) return 0;
		file_clus[i] = c;
		c = fat_next(c);
	}
	file_nclus = n;
	file_size = e->size;
	return 1;
}

static uint32_t nds_dir;    /* directory cluster holding our .nds (0 = FAT12/16 root) */
static int path_lookup(const char *path, dirent_t *out)
{
	uint32_t dir = fs.root_clus;
	while (*path == '/') path++;
	while (*path) {
		const char *end = path;
		while (*end && *end != '/') end++;
		int len = end - path;
		dir_it_t it; dirent_t e; int found = 0;
		dir_open(&it, dir);
		while (dir_read(&it, &e)) {
			if ((int)strlen(e.name) == len && ieq(e.name, path, len)) { found = 1; break; }
		}
		if (!found) return 0;
		if (!*end) { *out = e; nds_dir = dir; return !(e.attr & 0x10); }
		if (!(e.attr & 0x10)) return 0;
		dir = e.clus;
		if (dir == 0 && fs.fat_type == 32) dir = fs.root_clus;
		path = end + 1;
	}
	return 0;
}

/* is this file (first cluster) our own .nds? */
static int is_our_nds(const dirent_t *e)
{
	if (e->size < 0x200 || e->clus < 2) return 0;
	if (!read_sec(clus_lba(e->clus))) return 0;
	return !memcmp(secbuf, storage_info.gamecode, 16);
}

static int search_dir(uint32_t clus, int depth, dirent_t *found)
{
	dir_it_t it; dirent_t e;
	static uint32_t subs[4][24];
	int nsub = 0;
	dir_open(&it, clus);
	while (dir_read(&it, &e)) {
		if (e.name[0] == '.') continue;
		if (e.attr & 0x10) { if (nsub < 24 && depth < 4) subs[depth][nsub++] = e.clus; continue; }
		int l = strlen(e.name);
		if (l > 4 && ieq(e.name + l - 4, ".nds", 4) && is_our_nds(&e)) { *found = e; nds_dir = clus; return 1; }
	}
	for (int i = 0; i < nsub; i++)
		if (search_dir(subs[depth][i], depth + 1, found)) return 1;
	return 0;
}

/* -------------------------------------------------------------- card read */

#define REG_AUXSPICNTH (*(volatile uint8_t *)HWP(0x040001A1))
#define REG_ROMCTRL    (*(volatile uint32_t *)HWP(0x040001A4))
#define REG_CARDCMD    ((volatile uint8_t *)HWP(0x040001A8))
#define REG_CARDDATA   (*(volatile uint32_t *)HWP(0x04100010))
#define REG_EXMEMCNT   (*(volatile uint16_t *)HWP(0x04000204))

static int card_read_block(uint32_t addr, uint32_t *dst)
{
	uint32_t ctrl = *(volatile uint32_t *)0x02FFFE60;     /* header: normal command port settings */
	while (REG_ROMCTRL & 0x80000000) ;
	REG_AUXSPICNTH = 0x80;
	REG_CARDCMD[0] = 0xB7;
	REG_CARDCMD[1] = addr >> 24; REG_CARDCMD[2] = addr >> 16; REG_CARDCMD[3] = addr >> 8; REG_CARDCMD[4] = addr;
	REG_CARDCMD[5] = REG_CARDCMD[6] = REG_CARDCMD[7] = 0;
	REG_ROMCTRL = (ctrl & ~0x07000000) | 0x80000000 | 0x20000000 | (1 << 24);
	uint32_t n = 0;
	for (uint32_t guard = 0; guard < 4000000; guard++) {
		uint32_t c = REG_ROMCTRL;
		if (c & 0x00800000) { uint32_t v = REG_CARDDATA; if (n < 128) dst[n] = v; n++; }
		if (!(c & 0x80000000)) break;
	}
	return n >= 128;
}

/* ---------------------------------------------------------------- public */

static int mode;   /* 0 none, 1 FAT, 2 card */

int storage_init(uint8_t *(*alloc)(uint32_t))
{
	alloc_fn = alloc;
	mode = 0;
	storage_info.method = "none";
	memcpy(storage_info.gamecode, (const void *)0x02FFFE00, 16);
	REG_EXMEMCNT &= ~((1 << 11) | (1 << 7));           /* slot-1 and slot-2 to the ARM9 */

	DBG("dldi '%c%c%c%c'", _io_dldi_stub.io_type[0], _io_dldi_stub.io_type[1], _io_dldi_stub.io_type[2], _io_dldi_stub.io_type[3]);
	storage_info.err = "ok";
	int fat_ok = 0;
	const char *how = "SD (DLDI)";
	if (!memcmp(_io_dldi_stub.io_type, "DLDI", 4)) storage_info.err = "DLDI not patched";
	else if (!_io_dldi_stub.startup()) storage_info.err = "DLDI startup failed";
	else if (!_io_dldi_stub.is_inserted()) storage_info.err = "no card inserted";
	else if (!fat_mount()) storage_info.err = "no FAT16/32 partition";
	else { fat_ok = 1; blk_canwrite = (_io_dldi_stub.features & 2) != 0; }
	if (!fat_ok && dsi_mode) {
		/* DSi mode: the console's own SD card slot, through the ARM7 */
		static char e[48];
		int r = sd_call(1, 0, 0, 0, 12000000);     /* init with retries can take a few seconds */
		blk_rd = dsisd_rd; blk_wr = dsisd_wr;
		secbuf_lba = 0xffffffff;
		if (r == -1) storage_info.err = "DSi SD: no answer from the ARM7";
		else if (r) {
			static const char hx[] = "0123456789ABCDEF";
			uint32_t st = IPC->sd_flags;              /* on failure: status bits of the failing command */
			strcpy(e, "DSi SD: init failed (step 00, 00000000)");
			int l = strlen(e);
			e[l - 13] = '0' + r / 10 % 10; e[l - 12] = '0' + r % 10;
			for (int i = 0; i < 8; i++) e[l - 9 + i] = hx[(st >> (28 - 4 * i)) & 15];
			storage_info.err = e;
		}
		else if (!fat_mount()) storage_info.err = "DSi SD: no FAT16/32 partition";
		else { fat_ok = 1; blk_canwrite = IPC->sd_flags & 1; how = "DSi SD card"; }
		if (!fat_ok) { blk_rd = dldi_rd; blk_wr = dldi_wr; }
	}
	if (fat_ok) {
		dirent_t e; int ok = 0;
		/* argv (devkitPro convention) */
		volatile uint32_t *argvs = (volatile uint32_t *)0x02FFFE70;   /* (a mirror of 0x023FFE70 on a DS) */
		DBG("argv %x %x", argvs[0], argvs[1]);
		if (argvs[0] == 0x5f617267 && argvs[1]) {
			const char *cmd = (const char *)((argvs[1] & 0x00ffffff) | 0x02000000);
			const char *p = cmd;
			for (const char *q = cmd; *q && q < cmd + 8; q++) if (q[0] == ':' && q[1] == '/') { p = q + 1; break; }
			strncpy(storage_info.path, p, sizeof(storage_info.path) - 1);
			ok = path_lookup(p, &e);
			DBG("argv %s: %d", p, ok);
		}
		if (!ok) {
			storage_info.path[0] = 0;
			ok = search_dir(fs.root_clus, 0, &e);
			if (ok) strncpy(storage_info.path, e.name, sizeof(storage_info.path) - 1);
		}
		DBG("found %d size %d", ok, ok ? e.size : 0);
		if (ok && file_open_entry(&e)) { mode = 1; storage_info.method = how; return 1; }
		storage_info.err = ok ? "cluster chain error" : "own .nds not found on card";
	}
	/* card reads: verify by reading back our own header */
	static uint32_t blk[128] __attribute__((aligned(32)));
	if (card_read_block(0, blk) && !memcmp((uint8_t *)blk, storage_info.gamecode, 16)) {
		mode = 2; storage_info.method = "Slot-1 card reads"; return 1;
	}
	return 0;
}

int storage_read(uint32_t off, void *dst, uint32_t len)
{
	uint8_t *d = (uint8_t *)dst;
	if (mode == 1) {
		if (off + len > file_size) return 0;
		uint32_t cshift = 9 + fs.clus_shift;
		while (len) {
			uint32_t ci = off >> cshift, co = off & ((1u << cshift) - 1);
			uint32_t lba = clus_lba(file_clus[ci]) + (co >> 9);
			uint32_t so = off & 511;
			if (so == 0 && len >= 512 && !((uintptr_t)d & 3)) {
				/* whole sectors straight into the destination (stay inside this cluster) */
				uint32_t n = len >> 9, left = ((1u << cshift) - co) >> 9;
				if (n > left) n = left;
				if (!dev_read(lba, n, d)) return 0;
				d += n << 9; off += n << 9; len -= n << 9;
			} else {
				if (!read_sec(lba)) return 0;
				uint32_t n = 512 - so; if (n > len) n = len;
				memcpy(d, secbuf + so, n);
				d += n; off += n; len -= n;
			}
		}
		return 1;
	}
	if (mode == 2) {
		static uint32_t blk[128] __attribute__((aligned(32)));
		while (len) {
			uint32_t base = off & ~511u, so = off & 511;
			if (!card_read_block(base, blk)) return 0;
			uint32_t n = 512 - so; if (n > len) n = len;
			memcpy(d, (uint8_t *)blk + so, n);
			d += n; off += n; len -= n;
		}
		return 1;
	}
	return 0;
}

/* overwrite part of our own file (sector aligned, FAT/DLDI only): used for EEPROM saves */
int storage_write(uint32_t off, const void *src, uint32_t len)
{
	if (mode != 1 || (off & 511) || (len & 511) || off + len > file_size) return 0;
	if (!blk_canwrite) return 0;
	const uint8_t *s = (const uint8_t *)src;
	uint32_t cshift = 9 + fs.clus_shift;
	while (len) {
		uint32_t ci = off >> cshift, co = off & ((1u << cshift) - 1);
		uint32_t lba = clus_lba(file_clus[ci]) + (co >> 9);
		memcpy(secbuf, s, 512);
		secbuf_lba = 0xffffffff;
		if (!blk_wr(lba, 1, secbuf)) return 0;
		s += 512; off += 512; len -= 512;
	}
	return 1;
}
int storage_can_write(void) { return mode == 1 && blk_canwrite; }

/* ------------------------------------------------------------ save file */
/* A separate file next to our .nds (8.3 name, FAT16/32), created on first use. */
typedef struct { uint32_t *clus, nclus, size; int ok; uint32_t *fixed, fixed_n; } fh_t;
static uint32_t prof_clus[1024], cfg_clus[64], rom_clus[8192];
static fh_t fhs[4] = { { 0 }, { 0, 0, 0, 0, prof_clus, 1024 }, { 0, 0, 0, 0, cfg_clus, 64 }, { 0, 0, 0, 0, rom_clus, 8192 } };
static fh_t *H = &fhs[0];
void storage_file_select(int i) { H = &fhs[i & 3]; }
#define sav_clus (H->clus)
#define sav_nclus (H->nclus)
#define sav_size (H->size)
#define sav_ok (H->ok)
static uint8_t wbuf[512] __attribute__((aligned(32)));

static int dev_write(uint32_t lba, const void *buf)
{
	if (lba == secbuf_lba) secbuf_lba = 0xffffffff;
	if (lba == fs.fat_cache_sec) fs.fat_cache_sec = 0xffffffff;
	return blk_wr(lba, 1, buf);
}

/* set FAT entry c = v in every FAT copy (FAT16/32) */
static int fat_set(uint32_t c, uint32_t v)
{
	uint32_t off = c * (fs.fat_type == 16 ? 2 : 4);
	for (uint32_t f = 0; f < fs.nfats; f++) {
		uint32_t sec = fs.fat_lba + f * fs.fatsz + off / 512;
		if (!dev_read(sec, 1, wbuf)) return 0;
		uint8_t *p = wbuf + (off & 511);
		if (fs.fat_type == 16) { p[0] = v; p[1] = v >> 8; }
		else { uint32_t o = rd32(p) & 0xf0000000; v = (v & 0x0fffffff) | o; p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
		if (!dev_write(sec, wbuf)) return 0;
	}
	return 1;
}
static uint32_t fat_get_raw(uint32_t c)
{
	uint32_t off = c * (fs.fat_type == 16 ? 2 : 4), sec = fs.fat_lba + off / 512;
	if (sec != fs.fat_cache_sec) { if (!dev_read(sec, 1, fs.fat_cache)) return 0xffffffff; fs.fat_cache_sec = sec; }
	return fs.fat_type == 16 ? rd16(fs.fat_cache + (off & 511)) : (rd32(fs.fat_cache + (off & 511)) & 0x0fffffff);
}

static int sav_chain(uint32_t c, uint32_t n)
{
	if (H->fixed) { if (n > H->fixed_n) return 0; sav_clus = H->fixed; }
	else sav_clus = (uint32_t *)alloc_fn(n * 4 + 4);
	if (!sav_clus) return 0;
	for (uint32_t i = 0; i < n; i++) {
		if (c < 2 || c >= 0x0ffffff0) return 0;
		sav_clus[i] = c;
		c = fat_next(c);
	}
	sav_nclus = n;
	return 1;
}

/* open (or create, filled with 0xFF) the save file name83 ("NAME    EXT") of at least size bytes */
int storage_sav_open(const char *name83, uint32_t size, int *created)
{
	*created = 0; sav_ok = 0;
	if (mode != 1 || !blk_canwrite || fs.fat_type == 12) return 0;
	uint32_t csize = 512u << fs.clus_shift, need = (size + csize - 1) / csize;
	/* look for it, remember the first free entry */
	dir_it_t it; dirent_t e;
	uint32_t free_lba = 0, free_idx = 0;
	dir_open(&it, nds_dir);
	for (;;) {
		/* raw scan of 32-byte entries (dir_read skips deleted ones) */
		uint32_t lba = (it.root_fixed ? fs.root_lba : clus_lba(it.clus)) + it.sec_in;
		if (!read_sec(lba)) return 0;
		int end = 0;
		for (int i = 0; i < 16; i++) {
			const uint8_t *p = secbuf + 32 * i;
			if (p[0] == 0 || p[0] == 0xE5) { if (!free_lba) { free_lba = lba; free_idx = i; } if (p[0] == 0) { end = 1; break; } continue; }
			if (p[11] != 0x0F && !memcmp(p, name83, 11)) {
				e.clus = rd16(p + 26) | (fs.fat_type == 32 ? (uint32_t)rd16(p + 20) << 16 : 0);
				e.size = rd32(p + 28);
				if (e.size < size) return 0;
				if (!sav_chain(e.clus, (e.size + csize - 1) / csize)) return 0;
				sav_size = e.size; sav_ok = 1;
				return 1;
			}
		}
		if (end) break;
		it.sec_in++;
		if (it.root_fixed) { if (it.sec_in >= fs.root_secs) break; }
		else if (it.sec_in == fs.spc) {
			it.sec_in = 0;
			uint32_t nx = fat_next(it.clus);
			if (nx < 2 || nx >= 0x0ffffff0) break;
			it.clus = nx;
		}
	}
	if (!free_lba) return 0;                      /* directory full (not extended) */
	/* allocate a cluster chain */
	uint32_t first = 0, prev = 0, got = 0;
	for (uint32_t c = 2; c < fs.nclus + 2 && got < need; c++) {
		if (fat_get_raw(c) != 0) continue;
		if (!fat_set(c, 0x0fffffff)) return 0;
		if (prev && !fat_set(prev, c)) return 0;
		if (!first) first = c;
		prev = c; got++;
	}
	if (got < need) return 0;
	/* fill with 0xFF */
	memset(wbuf, 0xff, 512);
	for (uint32_t c = first, i = 0; i < need; i++) {
		for (uint32_t k = 0; k < fs.spc; k++) if (!dev_write(clus_lba(c) + k, wbuf)) return 0;
		c = fat_next(c);
	}
	/* directory entry */
	if (!dev_read(free_lba, 1, wbuf)) return 0;
	uint8_t *p = wbuf + 32 * free_idx;
	int was_end = p[0] == 0;
	memset(p, 0, 32);
	memcpy(p, name83, 11);
	p[11] = 0x20;                                 /* archive */
	p[20] = first >> 16; p[21] = first >> 24;
	p[26] = first; p[27] = first >> 8;
	p[28] = size; p[29] = size >> 8; p[30] = size >> 16; p[31] = size >> 24;
	/* 0x21: 2016-01-01 date, so the file does not look corrupt */
	p[24] = 0x21; p[25] = 0x48; p[18] = 0x21; p[19] = 0x48;
	(void)was_end;
	if (!dev_write(free_lba, wbuf)) return 0;
	if (!sav_chain(first, need)) return 0;
	sav_size = size; sav_ok = 1; *created = 1;
	return 1;
}

static int sav_io(uint32_t off, void *buf, uint32_t len, int wr)
{
	if (!sav_ok || (off & 511) || (len & 511) || off + len > sav_size) return 0;
	uint8_t *b = (uint8_t *)buf;
	uint32_t cshift = 9 + fs.clus_shift;
	if (wr && !((uintptr_t)b & 3)) { extern void dc_clean_range(const void *, uint32_t); dc_clean_range(b, len); }
	while (len) {
		uint32_t ci = off >> cshift, co = off & ((1u << cshift) - 1);
		uint32_t lba = clus_lba(sav_clus[ci]) + (co >> 9);
		if (!((uintptr_t)b & 3) && len >= 1024) {
			/* whole sectors straight from/to the buffer, through consecutive clusters */
			uint32_t n = ((1u << cshift) - co) >> 9;
			while (n < (len >> 9) && ci + 1 < sav_nclus && sav_clus[ci + 1] == sav_clus[ci] + 1) { ci++; n += 1u << fs.clus_shift; }
			if (n > (len >> 9)) n = len >> 9;
			if (lba <= secbuf_lba && secbuf_lba < lba + n) secbuf_lba = 0xffffffff;
			if (wr ? !blk_wr(lba, n, b) : !dev_read(lba, n, b)) return 0;
			b += n << 9; off += n << 9; len -= n << 9;
			continue;
		}
		if (wr) { memcpy(wbuf, b, 512); if (!dev_write(lba, wbuf)) return 0; }
		else { if (!dev_read(lba, 1, wbuf)) return 0; memcpy(b, wbuf, 512); }
		b += 512; off += 512; len -= 512;
	}
	return 1;
}
int storage_sav_read(uint32_t off, void *dst, uint32_t len) { return sav_io(off, dst, len, 0); }
int storage_sav_write(uint32_t off, const void *src, uint32_t len) { return sav_io(off, (void *)src, len, 1); }

/* ------------------------------------------------------------ directories */
static int dir_of(uint32_t c) { return (c == 0 && fs.fat_type == 32) ? (int)fs.root_clus : (int)c; }
uint32_t storage_nds_dir(void) { return nds_dir; }
/* "/a/b" -> directory cluster (FAT12/16 root = 0) */
int storage_dir_resolve(const char *path, uint32_t *out)
{
	if (mode != 1) return 0;
	uint32_t dir = fs.root_clus;
	while (*path == '/') path++;
	while (*path) {
		const char *end = path;
		while (*end && *end != '/') end++;
		int len = end - path, found = 0;
		dir_it_t it; dirent_t e;
		dir_open(&it, dir);
		while (dir_read(&it, &e))
			if ((e.attr & 0x10) && (int)strlen(e.name) == len && ieq(e.name, path, len)) { found = 1; break; }
		if (!found) return 0;
		dir = dir_of(e.clus);
		path = end; while (*path == '/') path++;
	}
	*out = dir;
	return 1;
}
/* calls fn for every entry (no volume labels, no "." entries); stops when fn returns 0 */
int storage_list_dir(uint32_t clus, int (*fn)(void *ctx, const char *name, int is_dir, uint32_t clus, uint32_t size), void *ctx)
{
	if (mode != 1) return 0;
	dir_it_t it; static dirent_t e;
	dir_open(&it, clus);
	while (dir_read(&it, &e)) {
		if (e.name[0] == '.' && (e.name[1] == 0 || (e.name[1] == '.' && e.name[2] == 0))) continue;
		if (!fn(ctx, e.name, (e.attr & 0x10) != 0, (e.attr & 0x10) ? (uint32_t)dir_of(e.clus) : e.clus, e.size)) break;
	}
	return 1;
}
/* ROM image file (read only) into handle 3 */
int storage_rom_open(uint32_t clus, uint32_t size)
{
	fh_t *k = H; H = &fhs[3];
	uint32_t csize = 512u << fs.clus_shift;
	int ok = sav_chain(clus, (size + csize - 1) / csize);
	if (ok) { sav_size = (size + 511) & ~511u; sav_ok = 1; }
	H = k;
	return ok;
}
int storage_rom_read(uint32_t off, void *dst, uint32_t len)
{
	fh_t *k = H; H = &fhs[3];
	int ok;
	if (!(off & 511) && !(len & 511)) ok = sav_io(off, dst, len, 0);
	else {
		/* unaligned: through a sector buffer */
		static uint8_t sb[512] __attribute__((aligned(32)));
		uint8_t *d = (uint8_t *)dst; ok = 1;
		while (len && ok) {
			uint32_t so = off & 511, n = 512 - so; if (n > len) n = len;
			ok = sav_io(off - so, sb, 512, 0);
			memcpy(d, sb + so, n); d += n; off += n; len -= n;
		}
	}
	H = k;
	return ok;
}
