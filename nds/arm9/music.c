// license:GPL-2.0+
// copyright-holders:Team Europe
/* Credits music: a drum-heavy breakbeat loop, synthesised at run time (no sample data in the program).
 * 8 bars at ~128 BPM in A minor: kick, snare with ghost notes and a fill, hats, crash, a saw bass that ducks
 * under the kick, and off-beat chord stabs from bar 3. 16-bit mono at 16380 Hz, rendered in pieces so the
 * playback can start right away. Plain integer C (also builds on a PC for listening tests). */
#include <stdint.h>
#include "music.h"

#define SPS      1920                     /* samples per 16th note: 16380*60/(1920*4) = 128 BPM */
#define BAR      (16 * SPS)

/* ---- helpers */
static int16_t sine_tab[1024];
static uint32_t rnd = 0x12345678u;
static inline int32_t noise(void) { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return (int32_t)(rnd >> 16) - 32768; }
static inline int32_t sine(uint32_t ph) { return sine_tab[ph >> 22]; }
/* phase increment for a frequency in 1/16 Hz units: hz16 * 2^32 / (16 * rate), as a multiply (no division) */
#define INC_K     ((uint32_t)(17592186044416ull / MUSIC_RATE))        /* 2^44 / rate */
#define INC(hz16) ((uint32_t)(((uint64_t)(hz16) * INC_K) >> 16))
/* decay factor (Q16) for a time constant in ms */
static uint32_t decay(uint32_t ms)
{
	/* exp(-1/(ms*rate/1000)) ~ 1 - 1000/(ms*rate), good enough for these lengths */
	uint32_t n = ms * MUSIC_RATE / 1000;
	return 65536u - (65536u + n / 2) / n;
}
#define ENV(e, d) ((e) = (int32_t)(((int64_t)(e) * (d)) >> 16))

/* ---- voices (envelopes Q15) */
static struct { uint32_t ph; int32_t amp, pit, vel; } kick;
static struct { uint32_t ph; int32_t na, ta, vel, hp; } snare;
static struct { int32_t a, vel, d, h1, h2; } hat;
static struct { int32_t a, h; } crash;
static struct { uint32_t ph, inc; int32_t a, lp, cut, vel; } bass;
static struct { uint32_t ph[3], inc[3]; int32_t a, lp; } stab;
static uint32_t d_kick, d_kpit, d_sn, d_st, d_hc, d_ho, d_cr, d_bass, d_cut, d_stab;

/* ---- the song */
/* bass roots per bar (1/16 Hz units, octave 2) and chord per bar (octave 4) */
static const uint32_t root[8] = { 1760, 1760, 1397, 1568, 1760, 1760, 1397, 1319 };   /* A A F G A A F E */
static const uint16_t chord[8][3] = {
	{ 440, 523, 659 }, { 440, 523, 659 }, { 349, 440, 523 }, { 392, 494, 587 },
	{ 440, 523, 659 }, { 440, 523, 659 }, { 349, 440, 523 }, { 330, 415, 494 } };
/* per 16th: kick / snare / hat velocity (0..9), bass note (0 none, 1 root, 2 octave, 3 fifth) */
static const char K[] = "9.....7..8....5.";
static const char S[] = "....9.......9...";
static const char G[] = ".......3.3....4.";     /* ghost snares (bars 5..7) */
static const char H[] = "6363636O63636363";     /* O = open hat */
static const char B[] = "1..1..2..1.3..2.";

static int pos;                                /* samples rendered */

static void trigger(int step)
{
	int bar = step >> 4, s = step & 15;
	int k = K[s] != '.' ? K[s] - '0' : 0;
	int sn = S[s] != '.' ? S[s] - '0' : 0;
	if (bar >= 4 && bar < 7 && G[s] != '.') sn = G[s] - '0';
	if (bar == 7 && s >= 8) { sn = 3 + (s - 8); if (s == 15) sn = 9; k = (s == 8 || s == 11) ? 8 : 0; }   /* fill */
	if (bar == 3 && s == 14) k = 7;
	if (k) { kick.amp = 32767; kick.pit = 32767; kick.ph = 0; kick.vel = k * 3641; }
	if (sn) { snare.na = 32767; snare.ta = 32767; snare.ph = 0; snare.vel = sn * 3641; }
	if (H[s] == 'O') { hat.a = 32767; hat.vel = 5 * 3641; hat.d = (int32_t)d_ho; }
	else if (!(bar == 7 && s >= 12)) { hat.a = 32767; hat.vel = (H[s] - '0') * 3641; hat.d = (int32_t)d_hc; }
	if (step == 0) crash.a = 32767;
	int b = B[s] != '.' ? B[s] - '0' : 0;
	if (bar == 7 && s >= 12) b = 0;
	if (b) {
		uint32_t f = root[bar] * (b == 2 ? 2 : 1);
		if (b == 3) f = root[bar] * 3 / 2;
		bass.inc = INC(f); bass.a = 32767; bass.cut = 32767; bass.vel = (b == 1 ? 9 : 7) * 3641;
	}
	if (bar >= 2 && (s == 6 || s == 14 || (bar == 6 && s == 11))) {
		for (int i = 0; i < 3; i++) { stab.inc[i] = INC(chord[bar][i] * 16); stab.ph[i] = (uint32_t)i << 30; }
		stab.a = 32767;
	}
}

void music_begin(void)
{
	for (int i = 0; i < 1024; i++) {
		/* Bhaskara's sine approximation (no libm), error < 0.2 % */
		uint32_t q = (uint32_t)(i & 511) * (512 - (i & 511));      /* 0..65536 */
		uint32_t den = (1310720 - 4 * q) >> 4;                      /* 65536..81920 */
		int32_t v = (int32_t)((q << 15) / den); if (v > 32767) v = 32767;
		sine_tab[i] = (int16_t)(i < 512 ? v : -v);
	}
	d_kick = decay(220); d_kpit = decay(28); d_sn = decay(110); d_st = decay(45);
	d_hc = decay(22); d_ho = decay(160); d_cr = decay(900); d_bass = decay(260); d_cut = decay(120); d_stab = decay(170);
	kick.amp = snare.na = snare.ta = hat.a = crash.a = bass.a = stab.a = 0;
	bass.lp = stab.lp = hat.h1 = hat.h2 = snare.hp = crash.h = 0;
	rnd = 0x12345678u;
	pos = 0;
}

int music_render(int16_t *buf, int n)
{
	int done = 0;
	while (done < n && pos < MUSIC_LEN) {
		if (pos % SPS == 0) trigger(pos / SPS);
		int32_t mix = 0;
		/* kick: sine with a fast pitch drop and a click; punchy second harmonic for small speakers */
		if (kick.amp > 8) {
			uint32_t hz16 = 16 * 48 + (uint32_t)((16 * 130 * (int64_t)kick.pit) >> 15);
			kick.ph += INC(hz16);
			int32_t s = sine(kick.ph) + (sine(kick.ph * 2) >> 2);
			int32_t v = (int32_t)(((int64_t)s * kick.amp) >> 15);
			mix += (int32_t)(((int64_t)v * kick.vel) >> 15);
			ENV(kick.amp, d_kick); ENV(kick.pit, d_kpit);
		}
		/* snare: band-limited noise plus a short 190 Hz body */
		if (snare.na > 8) {
			int32_t nz = noise(), hp = nz - snare.hp; snare.hp = nz;
			snare.ph += INC(16 * 190);
			int32_t v = (int32_t)(((int64_t)(hp >> 1) * snare.na) >> 15) + (int32_t)(((int64_t)sine(snare.ph) * snare.ta) >> 16);
			mix += (int32_t)(((int64_t)v * snare.vel) >> 15) * 3 / 4;
			ENV(snare.na, d_sn); ENV(snare.ta, d_st);
		}
		/* hats: high-passed noise */
		if (hat.a > 8) {
			int32_t nz = noise(), h1 = nz - hat.h1; hat.h1 = nz;
			int32_t h2 = h1 - hat.h2; hat.h2 = h1;
			int32_t v = (int32_t)(((int64_t)(h2 >> 2) * hat.a) >> 15);
			mix += (int32_t)(((int64_t)v * hat.vel) >> 15) / 3;
			ENV(hat.a, (uint32_t)hat.d);
		}
		/* crash at the top of the loop */
		if (crash.a > 8) {
			int32_t nz = noise(), h = nz - crash.h; crash.h = nz;
			mix += (int32_t)(((int64_t)(h >> 2) * crash.a) >> 15) / 3;
			ENV(crash.a, d_cr);
		}
		/* bass: saw through a decaying low-pass, ducked by the kick */
		if (bass.a > 8) {
			bass.ph += bass.inc;
			int32_t saw = (int32_t)(bass.ph >> 16) - 32768;
			int32_t c = 1200 + (bass.cut >> 3);                 /* filter coefficient (Q15) */
			bass.lp += (int32_t)(((int64_t)(saw - bass.lp) * c) >> 15);
			int32_t duck = 32767 - (kick.amp * 3 >> 2);
			int32_t v = (int32_t)(((int64_t)bass.lp * bass.a) >> 15);
			v = (int32_t)(((int64_t)v * duck) >> 15);
			mix += (int32_t)(((int64_t)v * bass.vel) >> 15) / 2;
			ENV(bass.a, d_bass); ENV(bass.cut, d_cut);
		}
		/* chord stab: three detuned saws, soft low-pass */
		if (stab.a > 8) {
			int32_t s = 0;
			for (int i = 0; i < 3; i++) { stab.ph[i] += stab.inc[i]; s += (int32_t)(stab.ph[i] >> 16) - 32768; }
			stab.lp += (s / 3 - stab.lp) >> 2;
			mix += (int32_t)(((int64_t)stab.lp * stab.a) >> 15) / 5;
			ENV(stab.a, d_stab);
		}
		/* master: gain and a soft knee instead of hard clipping */
		mix = mix * 5 / 8;
		if (mix > 24000) mix = 24000 + (mix - 24000) / 4;
		if (mix < -24000) mix = -24000 + (mix + 24000) / 4;
		if (mix > 32767) mix = 32767;
		if (mix < -32768) mix = -32768;
		buf[pos++] = (int16_t)mix;
		done++;
	}
	return MUSIC_LEN - pos;
}
