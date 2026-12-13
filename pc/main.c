// license:GPL-2.0+
// copyright-holders:Team Europe
/* Headless PC test harness for the spgds core */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../core/spg.h"
#include "../core/spg_audio.h"
#include "../core/render_sw.h"
#include "../core/render_fast.h"

static uint16_t *rom;
static spu_t spu;
static uint32_t fb[240][320];
FILE *trace_fp;
#ifdef SPG_PROFILE
int prof_src; uint32_t prof_cnt[3][2048];
#endif

static long areads[0x800];
uint16_t fe_audio_read(uint32_t off) { areads[off&0x7ff]++; return spu_read(&spu, off); }
static long awrites[0x800];
static FILE *spulog; static uint32_t wav_samples_pub;
void fe_audio_write(uint32_t off, uint16_t d) { if (spulog) { uint32_t r[2] = { wav_samples_pub, (off << 16) | d }; fwrite(r, 4, 2, spulog); } awrites[off&0x7ff]++; if (getenv("ALOG") && off>=0x400) fprintf(stderr,"A %03x=%04x f%d l%d\n",off,d,spg.frame,spg.vpos); spu_write(&spu, off, d); }
static uint16_t spu_mem(uint32_t a) { return spg_mem_read(a); }
static const uint16_t *spu_page(uint32_t a) { a &= 0x3fffff; if (a < 0x4000) return 0; return spg.rom + ((a & spg.rom_mask) & ~0x7ffu); }

void stats_vblank(void); void stats_dump(void);
#ifdef DSSIM
void video_init(void); void video_frame(void); void video_vblank(void); void video_sim_render(uint32_t out[192][256]);
static uint32_t dsfb[192][256];
#endif
static void vblank(void)
{
	stats_vblank();
#ifdef DSSIM
	video_frame();
#endif
#ifdef SPG_PROFILE
	prof_src = 1;
#endif
	for (int y = 0; y < 240; y++) render_sw_line(y, fb[y]);
	if (getenv("RFTIME")) {
		struct timespec a, b; static double tot[64]; static int nf;
		clock_gettime(CLOCK_MONOTONIC, &a);
		for (int rep = 0; rep < 20; rep++) { render_fast_begin(); for (int y = 0; y < 240; y++) render_fast_line(y); }
		clock_gettime(CLOCK_MONOTONIC, &b);
		double us = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 20e3;
		tot[nf / 100 % 64] += us; nf++;
		if (nf % 100 == 0) fprintf(stderr, "RFT f%d %.0f us/frame  r0 %04x %04x r1 %04x %04x spr %04x\n", nf, tot[(nf - 1) / 100 % 64] / 100,
			spg.vregs[0x12], spg.vregs[0x13], spg.vregs[0x18], spg.vregs[0x19], spg.vregs[0x42]);
	}
	if (getenv("RFCHECK")) {
		/* compare the fast renderer with the reference */
		static long frames, bad;
		static uint16_t sr[0x2800], sv[0x1800], sg[0x100];
		memcpy(sr, spgm.ram, sizeof sr); memcpy(sv, spgv.vram, sizeof sv); memcpy(sg, spg.vregs, sizeof sg);
		render_fast_source(sr, sv, sg);
		render_fast_begin();
		int fade = spg.vregs[0x30];
		for (int y = 0; y < 240; y++) {
			const uint16_t *l = render_fast_line(y);
			for (int x = 0; x < 320; x++) {
				uint16_t px = (l[x] & 0x8000) ? 0 : l[x];
				int r = (px >> 10) & 31, g = (px >> 5) & 31, b = px & 31;
				r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
				if (fade) { r -= fade; g -= fade; b -= fade; if (r < 0) r = 0; if (g < 0) g = 0; if (b < 0) b = 0; }
				uint32_t c = (r << 16) | (g << 8) | b;
				if (c != fb[y][x]) { if (bad < 5) fprintf(stderr, "RF mismatch frame %ld y %d x %d: %06x vs %06x\n", frames, y, x, c, fb[y][x]); bad++; }
			}
		}
		frames++;
		if (frames % 300 == 0) fprintf(stderr, "RF frames %ld mismatches %ld\n", frames, bad);
	}
#ifdef SPG_PROFILE
	prof_src = 0;
#endif
}

#define AUDIO_RATE 32768
static int16_t abuf[AUDIO_RATE * 2];
static FILE *wav;
static uint32_t wav_samples;
static uint32_t audio_acc;

static unsigned pchist[0x400000];
static int pchist_on;
static void line_hook(int line)
{
	if (pchist_on) pchist[((cpu.r[R_SR] & 0x3f) << 16) | cpu.r[R_PC]]++;
	if (getenv("WATCH")) {
		static uint16_t last[4]; static int init; unsigned a[4] = { 0x4fe, 0x3f1, 0, 0 };
		sscanf(getenv("WATCH"), "%x,%x,%x,%x", &a[0], &a[1], &a[2], &a[3]);
		for (int i = 0; i < 4; i++) if (a[i] && (spgm.ram[a[i]] != last[i] || !init)) {
			fprintf(stderr, "W f%d l%d [%04x]=%04x pc %02x:%04x\n", spg.frame, line, a[i], spgm.ram[a[i]], cpu.r[R_SR] & 0x3f, cpu.r[R_PC]);
			last[i] = spgm.ram[a[i]];
		}
		init = 1;
	}
	/* produce audio samples proportionally to emulated time */
	audio_acc += AUDIO_RATE;
	int n = audio_acc / (SPG_LINES * 60);
	audio_acc -= n * SPG_LINES * 60;
	if (n > 0) {
#ifdef SPG_PROFILE
		prof_src = 2;
#endif
		if (getenv("FASTMIX")) { int k = 0; while (k < n) { int m = n - k > 256 ? 256 : n - k; spu_mix_fast(&spu, abuf + 2 * k, m); k += m; } } else spu_mix(&spu, abuf, n);
#ifdef SPG_PROFILE
		prof_src = 0;
#endif
		if (wav) { fwrite(abuf, 4, n, wav); wav_samples += n; }
		wav_samples_pub += n;
	}
	(void)line;
}

static void write_wav_header(FILE *f, uint32_t samples)
{
	uint32_t datalen = samples * 4;
	fseek(f, 0, SEEK_SET);
	fwrite("RIFF", 1, 4, f); uint32_t v = 36 + datalen; fwrite(&v, 4, 1, f);
	fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
	uint16_t s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
	v = AUDIO_RATE; fwrite(&v, 4, 1, f); v = AUDIO_RATE * 4; fwrite(&v, 4, 1, f);
	s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
	fwrite("data", 1, 4, f); fwrite(&datalen, 4, 1, f);
}

static void dump_ppm(const char *path)
{
	FILE *f = fopen(path, "wb");
	fprintf(f, "P6 320 240 255\n");
	for (int y = 0; y < 240; y++)
		for (int x = 0; x < 320; x++) {
			uint8_t c[3] = { fb[y][x] >> 16, fb[y][x] >> 8, fb[y][x] };
			fwrite(c, 1, 3, f);
		}
	fclose(f);
}

/* input script: lines "start end hexbits" */
typedef struct { int s, e; uint16_t bits; } inp_t;
static inp_t inps[256]; static int ninps;

int main(int argc, char **argv)
{
	if (argc < 4) { fprintf(stderr, "usage: %s rom frames outdir [dumpevery] [inputs] [trace_from_frame]\n", argv[0]); return 1; }
	FILE *f = fopen(argv[1], "rb");
	fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
	uint8_t *raw = malloc(sz); fread(raw, 1, sz, f); fclose(f);
	uint16_t *rawrom = malloc(sz);
	for (long i = 0; i < sz / 2; i++) rawrom[i] = raw[2 * i] | (raw[2 * i + 1] << 8);
	/* game configuration: $GAME or a "jak_xxx" path component */
	const game_t *game = 0;
	if (getenv("GAME")) game = game_find(getenv("GAME"));
	for (int i = 0; !game && i < game_count; i++) {
		char pat[64]; snprintf(pat, sizeof pat, "/%s/", game_table[i].id);
		if (strstr(argv[1], pat)) game = &game_table[i];
	}
	if (!game) game = game_find("jak_potc");
	fprintf(stderr, "game: %s (%s)\n", game->id, game->title);
	rom = malloc(0x400000 * 2);
	spg_build_map(game, rawrom, sz / 2, rom);
	if (getenv("MAPOUT")) { FILE *mf = fopen(getenv("MAPOUT"), "wb"); fwrite(rom, 2, 0x400000, mf); fclose(mf); }
	if (getenv("SPULOG")) spulog = fopen(getenv("SPULOG"), "wb");
	int frames = atoi(argv[2]);
	const char *outdir = argv[3];
	int every = argc > 4 ? atoi(argv[4]) : 60;
	if (argc > 5) {
		FILE *fi = fopen(argv[5], "r");
		while (fi && ninps < 256 && fscanf(fi, "%d %d %hx", &inps[ninps].s, &inps[ninps].e, &inps[ninps].bits) == 3) ninps++;
		if (fi) fclose(fi);
	}
	int trace_from = argc > 6 ? atoi(argv[6]) : -1;

	spg_init(rom, 0x400000);
	spg_set_game(game);
#ifdef USE_JIT
	{ void jit_backend_init(void); jit_backend_init(); }
#endif
	spu.read = spu_mem;
	if (getenv("FASTMIX")) spu.page_ptr = spu_page;
	spu_reset(&spu, AUDIO_RATE);
	spg_reset();
#ifdef DSSIM
	video_init();
#endif
	spg_hook_vblank = vblank;
	spg_hook_line = line_hook;
	char path[512];
	snprintf(path, sizeof path, "%s/audio.wav", outdir);
	wav = fopen(path, "wb");
	write_wav_header(wav, 0);

	clock_t t0 = clock();
	for (int fr = 0; fr < frames; fr++) {
		uint16_t in = 0;
#ifdef JIT_UC
		if (getenv("ICSIM") && fr == atoi(getenv("ICSIM"))) { void jit_icsim_reset(void); jit_icsim_reset(); }
#endif
		for (int i = 0; i < ninps; i++) if (fr >= inps[i].s && fr < inps[i].e) in |= inps[i].bits;
		if (getenv("DSKEYS") && game->in_portc) game_tvt_input(game, in, 0, 0, 0);
		if (getenv("DSKEYS")) { game_map_adc(game, in, spg.adc); in = game_map_input(game, in); }
		spg.input = in;
		if (fr == trace_from) { snprintf(path, sizeof path, "%s/trace.txt", outdir); trace_fp = fopen(path, "w"); }
		if (trace_from >= 0 && fr == trace_from + 2 && trace_fp) { fclose(trace_fp); trace_fp = 0; }
		spg_run_frame();
#ifdef DSSIM
		video_vblank();
		if (getenv("VSTAT") && fr % 50 == 0) { extern struct { uint32_t cells_checked, cells_drawn, tiles_drawn, tex_converted, tex_flushes, uploads, sprites; } vstats; fprintf(stderr, "fr %d cells %u tiles %u tex %u spr %u flush %u\n", fr, vstats.cells_drawn, vstats.tiles_drawn, vstats.tex_converted, vstats.sprites, vstats.tex_flushes); vstats.cells_drawn = vstats.tiles_drawn = vstats.tex_converted = 0; }
#endif
#ifdef SPG_COUNT
		{ extern unsigned long long op_count; static unsigned long long last; static unsigned mx; unsigned d = op_count - last; last = op_count; if (d > mx && fr > 10) mx = d; if (fr % 250 == 0) { fprintf(stderr, "fr %d ops %u max %u\n", fr, d, mx); mx = 0; } }
#endif
		if (getenv("PCHIST") && fr == atoi(getenv("PCHIST"))) pchist_on = 1;
		if (getenv("BGDBG") && fr == atoi(getenv("BGDBG"))) { void bgdbg(void); bgdbg(); }
		if (getenv("SPRDBG") && fr == atoi(getenv("SPRDBG"))) { void spudbg(spu_t *); spudbg(&spu); }
		if (getenv("C3E") && fr % 100 == 0) fprintf(stderr, "fr %d c3e %04x\n", fr, spgm.ram[0xc3e]);
#ifdef RDHIST
		{ void rdh_dump(int); if (fr % 100 == 0) rdh_dump(fr); }
#endif
		if ((fr + 1) % every == 0) {
			snprintf(path, sizeof path, "%s/f%05d.ppm", outdir, fr + 1);
			dump_ppm(path);
#ifdef DSSIM
			{ video_sim_render(dsfb); snprintf(path, sizeof path, "%s/s%05d.ppm", outdir, fr + 1); FILE *sf = fopen(path, "wb"); fprintf(sf, "P6 256 192 255\n"); for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++) { uint8_t c[3] = { dsfb[y][x] >> 16, dsfb[y][x] >> 8, dsfb[y][x] }; fwrite(c, 1, 3, sf); } fclose(sf); }
#endif
		}
	}
	if (pchist_on) {
		for (int k = 0; k < 20; k++) { int b = 0; for (int i = 0; i < 0x400000; i++) if (pchist[i] > pchist[b]) b = i; if (!pchist[b]) break; fprintf(stderr, "pc %06X %u\n", b, pchist[b]); pchist[b] = 0; }
	}
	double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
#ifdef SPG_COUNT
	{ extern unsigned long long op_count; fprintf(stderr, "ops/frame %llu\n", op_count / frames); }
#endif
	fprintf(stderr, "%d frames in %.2fs (%.1f fps) pc=%06X\n", frames, secs, frames / secs,
		((cpu.r[R_SR] & 0x3f) << 16) | cpu.r[R_PC]);
	write_wav_header(wav, wav_samples);
	stats_dump();
#ifdef USE_JIT
	{ void jit_report(void); jit_report(); }
#ifdef JIT_UC
	if (getenv("ICSIM")) { void jit_icsim_report(int); jit_icsim_report(frames - atoi(getenv("ICSIM"))); }
#endif
#endif
#ifdef SPG_PROFILE
	{ FILE *pf = fopen("prof.bin","wb"); fwrite(prof_cnt,4,3*2048,pf); fclose(pf); }
#endif
	fprintf(stderr,"beat base %x count %x INT_CTRL %04x INT_ST %04x VIRQ_EN %x fiqsel %x irqen %d fiqen %d ine %d sirq %x irq %d fiq %d timebase %x timerA ctrl %x\n",
		spg.beat_base, spg.beat_count, spg.io[0x21], spg.io[0x22], spg.vregs[0x62], spg.fiq_vector, cpu.enable_irq, cpu.enable_fiq, cpu.ine, cpu.sirq, cpu.irq, cpu.fiq, spg.io[0x10], spg.io[0x13]);
	for (int i=0;i<0x800;i++) if (areads[i]) fprintf(stderr,"R%03x:%ld ",i,areads[i]); fprintf(stderr,"\n");
	for (int i=0;i<16;i++) fprintf(stderr,"vec %d = %04x\n", i, spg_mem_read(0xfff0+i));
	for (int i=0;i<0x800;i++) if (awrites[i]) fprintf(stderr,"%03x:%ld ",i,awrites[i]); fprintf(stderr,"\n");
	fclose(wav);
	return 0;
}
