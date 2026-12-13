// license:GPL-2.0+
// copyright-holders:Ryan Holtz, Jonathan Gevaryahu, Team Europe
// derived from MAME's SPG2xx audio (BSD-3-Clause, see LICENSE-MAME-BSD.txt)
/*
 * SPG2xx SPU - port of MAME's spg2xx_audio (BSD-3-Clause, Ryan Holtz, Jonathan Gevaryahu)
 * Fixed point, no floats, so it can run on the DS ARM7.
 */
#include <string.h>
#include "spg_audio.h"

static const uint16_t ima_step[89] = {
7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767 };
/* stands in for sample data whose ROM page is not available (yet): silence in every sample format
 * (8 bit 0x80 0x80, 16 bit 0x8080 ~ +128, ADPCM nibbles 0/8 ~ no movement) - 0 would be full negative scale */
#define SILENT_WORD 0x8080
#if defined(ARM7) && !defined(NO_ASM_KERNEL)
extern uint8_t silent_page[4096];   /* 0x80 bytes: stands in for a missing page in the asm kernel */
#endif
static const int8_t ima_index_shift[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
/* exact IMA difference per (step index, nibble & 7) and next step index per (step index, nibble & 7) */
uint16_t ima_diff[89][8];   /* up to 1.875 * 32767: needs 16 bits unsigned (asm kernel reads it too) */
uint8_t ima_next[89][8];
static void ima_tables(void)
{
	if (ima_diff[88][7]) return;
	for (int i = 0; i < 89; i++)
		for (int n = 0; n < 8; n++) {
			int st = ima_step[i], d = st >> 3;
			if (n & 4) d += st;
			if (n & 2) d += st >> 1;
			if (n & 1) d += st >> 2;
			ima_diff[i][n] = d;
			int nx = i + ima_index_shift[n];
			ima_next[i][n] = nx < 0 ? 0 : nx > 88 ? 88 : nx;
		}
}

static const uint32_t rampdown_counts[8] = { 13*4, 13*16, 13*64, 13*256, 13*1024, 13*4096, 13*8192, 13*8192 };
static const uint32_t envclk_counts[16] = { 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 8192, 8192, 8192, 8192 };

#define CH(c, r)  s->regs[((c) << 4) | (r)]
#define PH(c, r)  s->phase[((c) << 4) | (r)]

static inline int16_t ima_clock(spu_adpcm_t *a, uint8_t nib)
{
	int step = ima_step[a->step];
	int diff = step >> 3;
	if (nib & 4) diff += step;
	if (nib & 2) diff += step >> 1;
	if (nib & 1) diff += step >> 2;
	if (nib & 8) diff = -diff;
	int32_t sig = a->signal + diff;
	if (sig > 32767) sig = 32767; else if (sig < -32768) sig = -32768;
	a->signal = sig;
	int st = a->step + ima_index_shift[nib & 7];
	if (st > 88) st = 88; else if (st < 0) st = 0;
	a->step = st;
	return (int16_t)sig;
}

static inline uint32_t get_wave_addr(spu_t *s, int c) { return ((uint32_t)(CH(c, AUDIO_MODE) & 0x3f) << 16) | CH(c, AUDIO_WAVE_ADDR); }
static inline uint32_t get_loop_addr(spu_t *s, int c) { return ((uint32_t)((CH(c, AUDIO_MODE) >> 6) & 0x3f) << 16) | CH(c, AUDIO_LOOP_ADDR); }
static inline uint32_t get_env_addr(spu_t *s, int c) { return ((uint32_t)(CH(c, AUDIO_ENVELOPE_ADDR_HIGH) & 0x3f) << 16) | CH(c, AUDIO_ENVELOPE_ADDR); }
static inline void set_wave_addr(spu_t *s, int c, uint32_t a)
{
	CH(c, AUDIO_MODE) = (CH(c, AUDIO_MODE) & ~0x3f) | ((a >> 16) & 0x3f);
	CH(c, AUDIO_WAVE_ADDR) = a & 0xffff;
}
static inline void inc_wave_addr(spu_t *s, int c) { set_wave_addr(s, c, get_wave_addr(s, c) + 1); }
static inline int tone_mode(spu_t *s, int c) { return (CH(c, AUDIO_MODE) >> 12) & 3; }
static inline int is_adpcm(spu_t *s, int c) { return (CH(c, AUDIO_MODE) & 0x8000) != 0; }
static inline int is_16bit(spu_t *s, int c) { return (CH(c, AUDIO_MODE) & 0x4000) != 0; }
static inline int is_adpcm36(spu_t *s, int c) { return (CH(c, AUDIO_ADPCM_SEL) & 0x8000) != 0; }
static inline uint16_t get_edd(spu_t *s, int c) { return CH(c, AUDIO_ENVELOPE_DATA) & 0x7f; }
static inline void set_edd(spu_t *s, int c, uint16_t v) { CH(c, AUDIO_ENVELOPE_DATA) = (CH(c, AUDIO_ENVELOPE_DATA) & ~0x7f) | (v & 0x7f); }
static inline uint16_t get_env_count(spu_t *s, int c) { return CH(c, AUDIO_ENVELOPE_DATA) >> 8; }
static inline void set_env_count(spu_t *s, int c, uint16_t v) { CH(c, AUDIO_ENVELOPE_DATA) = get_edd(s, c) | (v << 8); }
static inline uint16_t get_env_load(spu_t *s, int c) { return CH(c, AUDIO_ENVELOPE1) & 0xff; }

static uint32_t envclk_frames(spu_t *s, int c)
{
	uint32_t v;
	if (c < 4) v = (s->ctrl[AUDIO_ENVCLK0] >> (c << 2)) & 15;
	else if (c < 8) v = (s->ctrl[AUDIO_ENVCLK0_HIGH] >> ((c - 4) << 2)) & 15;
	else if (c < 12) v = (s->ctrl[AUDIO_ENVCLK1] >> ((c - 8) << 2)) & 15;
	else v = (s->ctrl[AUDIO_ENVCLK1_HIGH] >> ((c - 12) << 2)) & 15;
	return envclk_counts[v] << 8;
}

static uint32_t rampdown_frames(spu_t *s, int c)
{
	return rampdown_counts[PH(c, AUDIO_RAMP_DOWN_CLOCK) & 7] << 8;
}

void spu_reset(spu_t *s, int rate)
{
	ima_tables();
#if defined(ARM7) && !defined(NO_ASM_KERNEL)
	for (int i = 0; i < 4096; i++) silent_page[i] = 0x80;
#endif
	uint16_t (*rd)(uint32_t) = s->read;
	const uint16_t *(*pp)(uint32_t) = s->page_ptr;
	void (*ph)(uint32_t) = s->page_hint;
	memset(s, 0, sizeof(*s));
	s->read = rd;
	s->page_ptr = pp;
	s->page_hint = ph;
	s->ctrl[AUDIO_CHANNEL_REPEAT] = 0x3f;
	s->ctrl[AUDIO_CHANNEL_ENV_MODE] = 0x3f;
	for (int i = 0; i < 16; i++) s->envclk_frame[i] = 4 << 8;
	s->k8 = (18000000u + (uint32_t)rate / 2) / (uint32_t)rate;   /* 70312.5*256/rate */
}

static void start_channel(spu_t *s, int c)
{
	s->ctrl[AUDIO_CHANNEL_STATUS] |= 1 << c;
	s->envelope_addr[c] = get_env_addr(s, c);
	set_env_count(s, c, get_env_load(s, c));
	s->adpcm[c].signal = 0; s->adpcm[c].step = 0;
	s->sample_shift[c] = 0;
	if (is_adpcm36(s, c)) memset(&s->a36[c], 0, sizeof(s->a36[c]));
}

static void stop_channel(spu_t *s, int c)
{
	s->ctrl[AUDIO_CHANNEL_STATUS] &= ~(1 << c);
	CH(c, AUDIO_MODE) &= ~0x8000;
	s->ctrl[AUDIO_CHANNEL_TONE_RELEASE] &= ~(1 << c);
	s->ctrl[AUDIO_ENV_RAMP_DOWN] &= ~(1 << c);
}

uint16_t spu_read(spu_t *s, uint32_t off)
{
	if (off < 0x200) return s->regs[off];
	if (off < 0x400) return s->phase[off - 0x200];
	return s->ctrl[off - 0x400];
}

void spu_write(spu_t *s, uint32_t off, uint16_t data)
{
	if (off < 0x200) {
		switch (off & 0xf0f) {
		case AUDIO_PAN_VOL: s->regs[off] = data & 0x7f7f; break;
		case AUDIO_ENVELOPE_DATA: s->regs[off] = data & 0xff7f; break;
		case AUDIO_ADPCM_SEL: s->regs[off] = data & 0xfe00; break;
		default: s->regs[off] = data; break;
		}
		return;
	}
	if (off < 0x400) {
		off -= 0x200;
		int c = (off >> 4) & 0x1f;
		switch (off & 0xf0f) {
		case AUDIO_PHASE_HIGH: s->phase[off] = data & 7; s->accum[c & 15] = 0; break;
		case AUDIO_PHASE_ACCUM_HIGH: case AUDIO_TARGET_PHASE_HIGH: case AUDIO_RAMP_DOWN_CLOCK:
			s->phase[off] = data & 7; break;
		case AUDIO_PHASE: s->phase[off] = data; s->accum[c & 15] = 0; break;
		default: s->phase[off] = data; break;
		}
		return;
	}
	off -= 0x400;
	if (off >= 0x400) return;
	switch (off) {
	case AUDIO_CHANNEL_ENABLE: {
		uint16_t changed = s->ctrl[off] ^ data;
		s->ctrl[off] = data;
		for (int c = 0; c < 16; c++) {
			uint16_t m = 1 << c;
			if (!(changed & m)) continue;
			if (data & m) {
				if (s->ctrl[AUDIO_CHANNEL_STOP] & m) continue;
				if (!(s->ctrl[AUDIO_CHANNEL_STATUS] & m)) start_channel(s, c);
			} else {
				if (s->ctrl[AUDIO_CHANNEL_STATUS] & m) stop_channel(s, c);
			}
		}
		break;
	}
	case AUDIO_MAIN_VOLUME: s->ctrl[off] = data & 0x7f; break;
	case AUDIO_CHANNEL_FIQ_STATUS: s->ctrl[off] &= ~data; break;
	case AUDIO_BEAT_BASE_COUNT: s->ctrl[off] = data & 0x7ff; break;
	case AUDIO_BEAT_COUNT:
		s->ctrl[off] &= ~(data & 0x4000);
		s->ctrl[off] &= 0x4000;
		s->ctrl[off] |= data & ~0x4000;
		break;
	case AUDIO_ENVCLK0: case AUDIO_ENVCLK1: {
		uint16_t changed = s->ctrl[off] ^ data;
		s->ctrl[off] = data;
		int co = off == AUDIO_ENVCLK0 ? 0 : 8;
		for (int b = 0; b < 4; b++)
			if (changed & (15 << (b << 2))) s->envclk_frame[b + co] = envclk_frames(s, b + co);
		break;
	}
	case AUDIO_ENVCLK0_HIGH: case AUDIO_ENVCLK1_HIGH: {
		uint16_t changed = s->ctrl[off] ^ data;
		s->ctrl[off] = data;
		int co = off == AUDIO_ENVCLK0_HIGH ? 0 : 8;
		for (int b = 0; b < 4; b++)
			if (changed & (15 << (b << 2))) s->envclk_frame[b + co + 4] = envclk_frames(s, b + co); /* sic (MAME) */
		break;
	}
	case AUDIO_ENV_RAMP_DOWN: {
		uint16_t old = s->ctrl[off];
		s->ctrl[off] = data & s->ctrl[AUDIO_CHANNEL_STATUS];
		uint16_t changed = old ^ s->ctrl[off];
		for (int c = 0; c < 16; c++)
			if ((changed & (1 << c)) && (data & (1 << c))) s->rampdown_frame[c] = rampdown_frames(s, c);
		break;
	}
	case AUDIO_CHANNEL_STOP: {
		uint16_t old = s->ctrl[off];
		s->ctrl[off] &= ~data;
		uint16_t changed = old ^ s->ctrl[off];
		for (int c = 0; c < 16; c++) {
			uint16_t m = 1 << c;
			if (!(changed & m)) continue;
			if (!(s->ctrl[AUDIO_CHANNEL_ENABLE] & m)) continue;
			if (!(s->ctrl[AUDIO_CHANNEL_STATUS] & m)) start_channel(s, c);
		}
		break;
	}
	case AUDIO_CONTROL: s->ctrl[off] = data & 0x9fe8; break;
	case AUDIO_CHANNEL_STATUS: break;
	case AUDIO_CHANNEL_ENV_IRQ: s->ctrl[off] &= ~data; break;
	case AUDIO_EQ_CUTOFF10: case AUDIO_EQ_CUTOFF32: case AUDIO_EQ_GAIN10: case AUDIO_EQ_GAIN32:
		s->ctrl[off] = data & 0x7f7f; break;
	default: s->ctrl[off] = data; break;
	}
}

static inline void loop_channel(spu_t *s, int c)
{
	set_wave_addr(s, c, get_loop_addr(s, c));
	s->sample_shift[c] = 0;
}

static uint16_t adpcm36_nybble(spu_t *s, int c, uint8_t data)
{
	int32_t shift = s->a36[c].header & 0xf;
	int16_t filter = (s->a36[c].header & 0x3f0) >> 4;
	int16_t f0 = filter | ((filter & 0x20) ? ~0x3f : 0);
	int16_t sdata = (int16_t)(data << 12);
	sdata = (sdata >> shift) + (((s->a36[c].prev0 * f0) + 32) >> 12);
	s->a36[c].prev1 = s->a36[c].prev0;
	s->a36[c].prev0 = sdata;
	return (uint16_t)sdata ^ 0x8000;
}

static int fetch_sample(spu_t *s, int c)
{
	CH(c, AUDIO_WAVE_DATA_PREV) = CH(c, AUDIO_WAVE_DATA);
	int tm = tone_mode(s, c);
	int a36 = is_adpcm36(s, c);
	if (a36 && tm != 0 && s->a36[c].remaining == 0) {
		s->a36[c].header = s->read(get_wave_addr(s, c));
		s->a36[c].remaining = 8;
		inc_wave_addr(s, c);
	}
	uint16_t raw = tm ? s->read(get_wave_addr(s, c)) : CH(c, AUDIO_WAVE_DATA);
	if (is_adpcm(s, c) || a36) {
		if (tm != 0 && raw == 0xffff) {
			if (tm == 1) {
				s->ctrl[AUDIO_CHANNEL_STOP] |= 1 << c;
				stop_channel(s, c);
				return 0;
			}
			loop_channel(s, c);
			CH(c, AUDIO_MODE) &= ~0x8000;
		} else {
			uint16_t w = raw >> s->sample_shift[c];
			uint8_t nib = w & 15;
			if (a36) CH(c, AUDIO_WAVE_DATA) = adpcm36_nybble(s, c, nib);
			else CH(c, AUDIO_WAVE_DATA) = (uint16_t)ima_clock(&s->adpcm[c], nib) ^ 0x8000;
		}
	} else if (is_16bit(s, c)) {
		if (tm != 0 && raw == 0xffff) {
			if (tm == 1) { stop_channel(s, c); return 0; }
			loop_channel(s, c);
		} else {
			CH(c, AUDIO_WAVE_DATA) = raw;
		}
	} else {
		if (tm != 0) {
			if (s->sample_shift[c]) raw &= 0xff00;
			else raw <<= 8;
			raw |= raw >> 8;
			if (raw == 0xffff) {
				if (tm == 1) {
					s->ctrl[AUDIO_CHANNEL_STOP] |= 1 << c;
					stop_channel(s, c);
					return 0;
				}
				loop_channel(s, c);
			} else {
				CH(c, AUDIO_WAVE_DATA) = raw;
			}
		}
	}
	return 1;
}

static int advance_channel(spu_t *s, int c)
{
	/* phase units: accum threshold is 2^17 per source sample at 70312.5Hz; scaled by k8/256 */
	uint32_t inc = (((uint32_t)(PH(c, AUDIO_PHASE_HIGH) & 7) << 16) | PH(c, AUDIO_PHASE)) * s->k8;
	s->accum[c] += inc;
	int playing = 1;
	while (s->accum[c] >= (131072u << 8)) {
		s->accum[c] -= (131072u << 8);
		playing = fetch_sample(s, c);
		if (!playing) break;
		if (is_adpcm(s, c) || is_adpcm36(s, c)) {
			s->sample_shift[c] += 4;
			if (s->sample_shift[c] >= 16) {
				s->sample_shift[c] = 0;
				inc_wave_addr(s, c);
				if (is_adpcm36(s, c)) s->a36[c].remaining--;
			}
		} else if (is_16bit(s, c)) {
			inc_wave_addr(s, c);
		} else {
			s->sample_shift[c] += 8;
			if (s->sample_shift[c] >= 16) {
				s->sample_shift[c] = 0;
				inc_wave_addr(s, c);
			}
		}
	}
	return playing;
}

static void rampdown_tick(spu_t *s, int c)
{
	uint8_t old = get_edd(s, c);
	uint8_t n = old - (CH(c, AUDIO_ENVELOPE_LOOP_CTRL) >> 9);
	if (n > old) n = 0;
	if (n) {
		set_edd(s, c, n);
		s->rampdown_frame[c] += rampdown_frames(s, c);
	} else {
		s->ctrl[AUDIO_CHANNEL_STOP] |= 1 << c;
		stop_channel(s, c);
	}
}

static void envelope_tick(spu_t *s, int c)
{
	uint16_t count = get_env_count(s, c);
	uint16_t edd = get_edd(s, c);
	if (count > 0) { count--; set_env_count(s, c, count); }
	if (count != 0) return;
	uint16_t e0 = CH(c, AUDIO_ENVELOPE0);
	uint16_t target = (e0 >> 8) & 0x7f;
	uint16_t inc = e0 & 0x7f;
	uint16_t nedd = edd;
	if (nedd != target) {
		if (e0 & 0x80) {
			nedd -= inc;
			if (nedd > edd) nedd = 0;
			else if (nedd < target) nedd = target;
			if (nedd == 0) {
				s->ctrl[AUDIO_CHANNEL_STOP] |= 1 << c;
				stop_channel(s, c);
				return;
			}
		} else {
			nedd += inc;
			if (nedd >= target) nedd = target;
		}
	}
	if (nedd == target) {
		uint16_t e1 = CH(c, AUDIO_ENVELOPE1);
		if (e1 & 0x100) {
			uint16_t rc = ((e1 >> 9) & 0x7f) - 1;
			if (rc == 0) {
				CH(c, AUDIO_ENVELOPE0) = s->read(s->envelope_addr[c]);
				CH(c, AUDIO_ENVELOPE1) = s->read(s->envelope_addr[c] + 1);
				CH(c, AUDIO_ENVELOPE_LOOP_CTRL) = s->read(s->envelope_addr[c] + 2);
				s->envelope_addr[c] = get_env_addr(s, c) + (CH(c, AUDIO_ENVELOPE_LOOP_CTRL) & 0x1ff);
			} else {
				CH(c, AUDIO_ENVELOPE1) = (e1 & ~0xfe00) | ((rc << 9) & 0xfe00);
			}
		} else {
			CH(c, AUDIO_ENVELOPE0) = s->read(s->envelope_addr[c]);
			CH(c, AUDIO_ENVELOPE1) = s->read(s->envelope_addr[c] + 1);
			s->envelope_addr[c] += 2;
		}
	}
	set_env_count(s, c, get_env_load(s, c));
	set_edd(s, c, nedd);
}

static inline void mix_one(spu_t *s, int32_t *lt, int32_t *rt)
{
	int32_t left = 0, right = 0;
	uint16_t status = s->ctrl[AUDIO_CHANNEL_STATUS];
	for (int c = 0; status; c++, status >>= 1) {
		if (!(status & 1)) continue;
		if (!advance_channel(s, c)) continue;
		int32_t smp = (int16_t)(CH(c, AUDIO_WAVE_DATA) ^ 0x8000);
		if (!(s->ctrl[AUDIO_CONTROL] & 0x0200)) {
			int32_t prev = (int16_t)(CH(c, AUDIO_WAVE_DATA_PREV) ^ 0x8000);
			int32_t lf = (s->accum[c] >> 17) & 0xff; /* accum/(2^17<<8) * 256 */
			smp = ((prev * (0x100 - lf)) >> 8) + ((smp * lf) >> 8);
		}
		smp = (smp * (int32_t)get_edd(s, c)) >> 7;
		int32_t vol = CH(c, AUDIO_PAN_VOL) & 0x7f;
		int32_t pan = (CH(c, AUDIO_PAN_VOL) >> 8) & 0x7f;
		int32_t pl, pr;
		if (pan < 0x40) { pl = 0x7f * vol; pr = pan * 2 * vol; }
		else { pl = (0x7f - pan) * 2 * vol; pr = 0x7f * vol; }
		left += ((int16_t)smp * (int16_t)pl) >> 14;
		right += ((int16_t)smp * (int16_t)pr) >> 14;

		uint16_t m = 1 << c;
		if (s->ctrl[AUDIO_ENV_RAMP_DOWN] & m) {
			s->rampdown_frame[c] -= s->k8;
			if (s->rampdown_frame[c] <= 0) { s->rampdown_frame[c] = 0; rampdown_tick(s, c); }
		} else if (!(s->ctrl[AUDIO_CHANNEL_ENV_MODE] & m)) {
			s->envclk_frame[c] -= s->k8;
			if (s->envclk_frame[c] <= 0) {
				envelope_tick(s, c);
				s->envclk_frame[c] += envclk_frames(s, c);
				if (s->envclk_frame[c] <= 0) s->envclk_frame[c] = envclk_frames(s, c);
			}
		}
	}
	if (s->ctrl[AUDIO_WAVE_IN_L]) left += (int32_t)s->ctrl[AUDIO_WAVE_IN_L] - 0x8000;
	if (s->ctrl[AUDIO_WAVE_IN_R]) right += (int32_t)s->ctrl[AUDIO_WAVE_IN_R] - 0x8000;
	if (((s->ctrl[AUDIO_CONTROL] >> 6) & 3) == 0) { left >>= 4; right >>= 4; }
	else { left >>= 2; right >>= 2; }
	int32_t mv = s->ctrl[AUDIO_MAIN_VOLUME];
	*lt = (int16_t)((left * mv) >> 7);
	*rt = (int16_t)((right * mv) >> 7);
}

void spu_mix(spu_t *s, int16_t *out, int n)
{
	for (int i = 0; i < n; i++) {
		int32_t l, r;
		mix_one(s, &l, &r);
		out[2 * i] = l; out[2 * i + 1] = r;
	}
}

void spu_mix_mono(spu_t *s, int16_t *out, int n)
{
	for (int i = 0; i < n; i++) {
		int32_t l, r;
		mix_one(s, &l, &r);
		out[i] = (l + r) >> 1;
	}
}

/* ------------------------------------------------------------------------
 * Channel-major mixer (same behaviour as mix_one(), but processes a whole
 * buffer per channel so the per-sample work stays small).  Used on the ARM7.
 */
static int fetch_step(spu_t *s, int c)
{
	if (!fetch_sample(s, c)) return 0;
	if (is_adpcm(s, c) || is_adpcm36(s, c)) {
		s->sample_shift[c] += 4;
		if (s->sample_shift[c] >= 16) {
			s->sample_shift[c] = 0;
			inc_wave_addr(s, c);
			if (is_adpcm36(s, c)) s->a36[c].remaining--;
		}
	} else if (is_16bit(s, c)) {
		inc_wave_addr(s, c);
	} else {
		s->sample_shift[c] += 8;
		if (s->sample_shift[c] >= 16) { s->sample_shift[c] = 0; inc_wave_addr(s, c); }
	}
	return 1;
}

/* decode+resample an IMA ADPCM channel into tmp[]; returns samples produced
 * (stops early at an end marker / page problem so the generic code takes over) */
typedef struct { uint32_t acc, inc, addr, shift; int32_t sig, stp, prev, cur; const uint16_t *pg; uint16_t raw; } adst_t;

/* decode+resample+mix one channel straight into the accumulators (al/ar, gains gl/gr);
 * returns samples produced (stops early at an end marker so the generic code can loop/stop) */
static inline __attribute__((always_inline)) int run_core(adst_t *st, int32_t *a2, int32_t gl, int32_t gr,
	int len, int interp, int kind, int mix, const uint16_t *(*page_ptr)(uint32_t))
{
	uint32_t acc = st->acc, inc = st->inc, addr = st->addr, shift = st->shift;
	int32_t sig = st->sig, stp = st->stp, prev = st->prev, cur = st->cur;
	uint32_t raw = st->raw;
	const uint16_t *pg = st->pg;
	const uint32_t TH = 131072u << 8;
	int32_t *const a2_0 = a2, *const end = a2 + 2 * len;
	if (len <= 0) return 0;
	if (!mix && kind != 0) {
		/* silent PCM channel: jump over the source samples unless an end marker is in the way */
		uint64_t total = (uint64_t)acc + (uint64_t)inc * (uint32_t)len;
		uint32_t f = (uint32_t)(total >> 25);
		if (f == 0) { st->acc = (uint32_t)total; return len; }
		if (f <= 8192) {
			/* source positions in units of samples: 8 bit = bytes, 16 bit = words */
			uint32_t bpos = kind == 2 ? addr * 2 + (shift ? 1 : 0) : addr;
			uint32_t bend = bpos + f;                  /* first sample not consumed */
			uint32_t wa = kind == 2 ? bpos >> 1 : bpos, we = kind == 2 ? (bend - 1) >> 1 : bend - 1;
			int ok = 1;
			uint32_t mpos = 0;
			const uint16_t *p = pg;
			uint32_t w = wa;
			while (w <= we && ok) {
				uint32_t aw = w & 0x3fffff;
				if (aw != w || (aw & 0x7ff) == 0 || w == wa) p = (w == addr) ? pg : page_ptr(aw);
				uint32_t lim = (aw | 0x7ff) - aw;         /* words left in this page after aw */
				uint32_t n = we - w + 1; if (n > lim + 1) n = lim + 1;
				if (!p) { w += n; continue; }
				const uint16_t *q = p + (aw & 0x7ff);
				if (kind == 2) {
					for (uint32_t k = 0; k < n; k++) {
						uint32_t v = q[k], bb = (w + k) * 2;
						if ((v & 0xff) == 0xff && bb >= bpos) { ok = 0; mpos = bb; break; }
						if ((v >> 8) == 0xff && bb + 1 < bend) { ok = 0; mpos = bb + 1; break; }
					}
				} else {
					for (uint32_t k = 0; k < n; k++) if (q[k] == 0xffff) { ok = 0; mpos = w + k; break; }
				}
				w += n;
			}
			uint32_t outs = len;
			uint64_t nacc = total & (TH - 1);
			if (!ok) {
				/* advance up to the marker: outputs whose fetches stay below it */
				uint32_t m = mpos - bpos;
				uint64_t lim = (uint64_t)(m + 1) << 25, a64 = acc;
				outs = 0;
				while (outs < (uint32_t)len && a64 + inc < lim) { a64 += inc; outs++; }
				if (outs == 0) goto exact;
				bend = bpos + m;
				nacc = a64 - ((uint64_t)m << 25);
				f = m;
			}
			if (f == 0) { st->acc = (uint32_t)nacc; return outs; }
			{
				/* last two consumed samples become prev/cur */
				int32_t smp[2];
				for (int k = 0; k < 2; k++) {
					uint32_t sp = bend - 2 + k;
					if (sp < bpos) { smp[k] = k == 0 ? (f == 1 ? cur : prev) : cur; continue; }
					uint32_t aw = (kind == 2 ? sp >> 1 : sp) & 0x3fffff;
					const uint16_t *pp = page_ptr(aw);
					uint32_t v = pp ? pp[aw & 0x7ff] : SILENT_WORD;
					if (kind == 2) { uint32_t b = (sp & 1) ? v >> 8 : v & 0xff; smp[k] = (int32_t)(int8_t)(b ^ 0x80) * 256 + (int32_t)b; }
					else smp[k] = (int16_t)(v ^ 0x8000);
				}
				uint32_t na = (kind == 2 ? bend >> 1 : bend) & 0x3fffff;
				st->pg = page_ptr(na);
				st->raw = st->pg ? st->pg[na & 0x7ff] : SILENT_WORD;
				st->addr = na; st->shift = kind == 2 ? (bend & 1) * 8 : 0;
				st->acc = (uint32_t)nacc;
				st->prev = smp[0]; st->cur = smp[1];
				return outs;
			}
		}
	exact:;
	}
	acc += inc;
	int nf = 2;                     /* samples fetched since the last interpolation segment (2+ = recompute) */
	int32_t cl = 0, cr = 0;         /* gain-scaled 'cur' of the last segment */
	for (;;) {
		/* fetch the source samples passed by this output sample */
		while (acc >= TH) {
			int32_t ns;
			nf++;
			if (kind == 0) {                      /* IMA ADPCM */
				if (raw == 0xffff) goto stop;
				uint32_t nib = (raw >> shift) & 15;
				int diff = ima_diff[stp][nib & 7];
				if (nib & 8) diff = -diff;
				sig += diff;
				if (sig > 32767) sig = 32767; else if (sig < -32768) sig = -32768;
				stp = ima_next[stp][nib & 7];
				ns = sig;
				shift += 4;
				if (shift >= 16) {
					shift = 0; addr = (addr + 1) & 0x3fffff;
					if (!(addr & 0x7ff)) pg = page_ptr(addr);
					raw = pg ? pg[addr & 0x7ff] : SILENT_WORD;
				}
			} else if (kind == 2) {               /* 8 bit PCM */
				uint32_t b = shift ? (raw >> 8) : (raw & 0xff);
				if (b == 0xff) goto stop;
				ns = (int32_t)(int8_t)(b ^ 0x80) * 256 + (int32_t)b;   /* (b<<8|b) ^ 0x8000 as int16 */
				shift ^= 8;
				if (!shift) {
					addr = (addr + 1) & 0x3fffff;
					if (!(addr & 0x7ff)) pg = page_ptr(addr);
					raw = pg ? pg[addr & 0x7ff] : SILENT_WORD;
				}
			} else {                              /* 16 bit PCM */
				if (raw == 0xffff) goto stop;
				ns = (int16_t)(raw ^ 0x8000);
				addr = (addr + 1) & 0x3fffff;
				if (!(addr & 0x7ff)) pg = page_ptr(addr);
				raw = pg ? pg[addr & 0x7ff] : SILENT_WORD;
			}
			prev = cur; cur = ns;
			acc -= TH;
		}
		/* output samples until the next fetch */
		if (!mix) {
			do { a2 += 2; if (a2 == end) goto done; acc += inc; } while (acc < TH);
		} else if (!interp) {
			int32_t vl = (cur * gl) >> 14, vr = (cur * gr) >> 14;
#if defined(ARM7) && !defined(NO_ASM_MIX)
			{
				register int32_t *ra2 asm("r0") = a2;
				register uint32_t racc asm("r1") = acc;
				register int32_t rx asm("r2"), ry asm("r3");
				asm volatile(
					"1:	ldmia	%[a2], {%[x], %[y]}\n"
					"	add	%[x], %[x], %[vl]\n"
					"	add	%[y], %[y], %[vr]\n"
					"	stmia	%[a2]!, {%[x], %[y]}\n"
					"	cmp	%[a2], %[end]\n"
					"	beq	2f\n"
					"	add	%[acc], %[acc], %[inc]\n"
					"	cmp	%[acc], #0x2000000\n"
					"	blo	1b\n"
					"2:\n"
					: [a2] "+r" (ra2), [acc] "+r" (racc), [x] "=&r" (rx), [y] "=&r" (ry)
					: [end] "r" (end), [inc] "r" (inc), [vl] "r" (vl), [vr] "r" (vr)
					: "cc", "memory");
				a2 = ra2; acc = racc;
				if (a2 == end) goto done;
			}
#else
			do {
				a2[0] += vl; a2[1] += vr; a2 += 2;
				if (a2 == end) goto done;
				acc += inc;
			} while (acc < TH);
#endif
		} else {
			/* interpolate the gain-scaled values (one multiply less per side) */
			/* the previous segment's scaled 'cur' is this segment's scaled 'prev' when exactly one sample came in */
			int32_t pl, pr;
			if (nf == 1) { pl = cl; pr = cr; }
			else { pl = (prev * gl) >> 14; pr = (prev * gr) >> 14; }
			nf = 0;
			cl = (cur * gl) >> 14; cr = (cur * gr) >> 14;
			int32_t dl = cl - pl, dr = cr - pr;
#if defined(ARM7) && !defined(NO_ASM_MIX)
			{
				/* hand-scheduled for the ARM7TDMI: everything in registers, ldm/stm on the accumulator pair */
				register int32_t *ra2 asm("r0") = a2;
				register uint32_t racc asm("r1") = acc;
				register int32_t rx asm("r2"), ry asm("r3");
				register int32_t rt asm("r12"), rm asm("lr");
				asm volatile(
					"1:	mov	%[t], %[acc], lsr #17\n"
					"	and	%[t], %[t], #255\n"
					"	ldmia	%[a2], {%[x], %[y]}\n"
					"	mul	%[m], %[dl], %[t]\n"
					"	add	%[x], %[x], %[pl]\n"
					"	add	%[x], %[x], %[m], asr #8\n"
					"	mul	%[m], %[dr], %[t]\n"
					"	add	%[y], %[y], %[pr]\n"
					"	add	%[y], %[y], %[m], asr #8\n"
					"	stmia	%[a2]!, {%[x], %[y]}\n"
					"	cmp	%[a2], %[end]\n"
					"	beq	2f\n"
					"	add	%[acc], %[acc], %[inc]\n"
					"	cmp	%[acc], #0x2000000\n"
					"	blo	1b\n"
					"2:\n"
					: [a2] "+r" (ra2), [acc] "+r" (racc), [x] "=&r" (rx), [y] "=&r" (ry), [t] "=&r" (rt), [m] "=&r" (rm)
					: [end] "r" (end), [inc] "r" (inc), [pl] "r" (pl), [dl] "r" (dl), [pr] "r" (pr), [dr] "r" (dr)
					: "cc", "memory");
				a2 = ra2; acc = racc;
				if (a2 == end) goto done;
			}
#else
			do {
				int32_t t = (acc >> 17) & 0xff;
				a2[0] += pl + ((dl * t) >> 8); a2[1] += pr + ((dr * t) >> 8); a2 += 2;
				if (a2 == end) goto done;
				acc += inc;
			} while (acc < TH);
#endif
		}
	}
stop:
	acc -= inc;                                       /* this output sample was not produced */
done:
	st->acc = acc; st->addr = addr; st->shift = shift; st->sig = sig; st->stp = stp;
	st->prev = prev; st->cur = cur; st->raw = raw; st->pg = pg;
	return (a2 - a2_0) / 2;
}

#define RUNFN(name, kind, mix, ip) \
	static int __attribute__((noinline)) name(adst_t *st, int32_t *a2, int32_t gl, int32_t gr, int len, \
		const uint16_t *(*pp)(uint32_t)) { return run_core(st, a2, gl, gr, len, ip, kind, mix, pp); }
RUNFN(run_adpcm_s, 0, 0, 0) RUNFN(run_adpcm_m, 0, 1, 0) RUNFN(run_adpcm_mi, 0, 1, 1)
RUNFN(run_pcm16_s, 1, 0, 0) RUNFN(run_pcm16_m, 1, 1, 0) RUNFN(run_pcm16_mi, 1, 1, 1)
RUNFN(run_pcm8_s, 2, 0, 0)  RUNFN(run_pcm8_m, 2, 1, 0)  RUNFN(run_pcm8_mi, 2, 1, 1)
typedef int (*runfn_t)(adst_t *, int32_t *, int32_t, int32_t, int, const uint16_t *(*)(uint32_t));
#if defined(ARM7) && !defined(NO_ASM_KERNEL)
extern int mix_pcm8i(adst_t *, int32_t *, int32_t, int32_t, int, const uint16_t *(*)(uint32_t));   /* nds/arm7/mix7.s */
extern int mix_adpcmi(adst_t *, int32_t *, int32_t, int32_t, int, const uint16_t *(*)(uint32_t));
#define RUN_PCM8_MI mix_pcm8i
#define RUN_ADPCM_MI mix_adpcmi
#else
#define RUN_PCM8_MI run_pcm8_mi
#define RUN_ADPCM_MI run_adpcm_mi
#endif
static const runfn_t runfns[3][3] = { { run_adpcm_s, run_adpcm_m, RUN_ADPCM_MI }, { run_pcm16_s, run_pcm16_m, run_pcm16_mi }, { run_pcm8_s, run_pcm8_m, RUN_PCM8_MI } };

static int32_t acc2[512];          /* stereo accumulator; kept zero between calls */
static void mix_channels(spu_t *s, int n);
#if defined(ARM7) && !defined(NO_ASM_KERNEL)
extern void mix_finish(int32_t *acc, int16_t *l, int16_t *r, int n, int32_t win_l, int32_t win_r, int sh, int32_t mv);   /* mix7.s */
#endif
static void mix_final_params(spu_t *s, int32_t *wl, int32_t *wr, int *sh, int32_t *mv)
{
	*wl = s->ctrl[AUDIO_WAVE_IN_L] ? (int32_t)s->ctrl[AUDIO_WAVE_IN_L] - 0x8000 : 0;
	*wr = s->ctrl[AUDIO_WAVE_IN_R] ? (int32_t)s->ctrl[AUDIO_WAVE_IN_R] - 0x8000 : 0;
	*sh = (((s->ctrl[AUDIO_CONTROL] >> 6) & 3) == 0) ? 4 : 2;
	*mv = s->ctrl[AUDIO_MAIN_VOLUME];
}
/* mix n samples into separate left/right buffers (accumulator is cleared on the way) */
void spu_mix_split(spu_t *s, int16_t *outl, int16_t *outr, int n)
{
	if (n > 256) n = 256;
	mix_channels(s, n);
	int32_t win_l, win_r, mv; int sh;
	mix_final_params(s, &win_l, &win_r, &sh, &mv);
#if defined(ARM7) && !defined(NO_ASM_KERNEL)
	mix_finish(acc2, outl, outr, n, win_l, win_r, sh, mv);
#else
	for (int i = 0; i < n; i++) {
		int32_t l = (((acc2[2 * i] + win_l) >> sh) * mv) >> 7;
		int32_t r = (((acc2[2 * i + 1] + win_r) >> sh) * mv) >> 7;
		if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
		if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
		outl[i] = l; outr[i] = r;
		acc2[2 * i] = acc2[2 * i + 1] = 0;
	}
#endif
}
void spu_mix_fast(spu_t *s, int16_t *out, int n)
{
	if (n > 256) n = 256;
	mix_channels(s, n);
	int32_t win_l, win_r, mv; int sh;
	mix_final_params(s, &win_l, &win_r, &sh, &mv);
	for (int i = 0; i < n; i++) {
		int32_t l = (((acc2[2 * i] + win_l) >> sh) * mv) >> 7;
		int32_t r = (((acc2[2 * i + 1] + win_r) >> sh) * mv) >> 7;
		if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
		if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
		out[2 * i] = l; out[2 * i + 1] = r;
		acc2[2 * i] = acc2[2 * i + 1] = 0;
	}
}
static void mix_channels(spu_t *s, int n)
{
	const int interp = !(s->ctrl[AUDIO_CONTROL] & 0x0200);
	for (int c = 0; c < 16; c++) {
		int pos = 0;
		while (pos < n && (s->ctrl[AUDIO_CHANNEL_STATUS] & (1 << c))) {
			uint16_t m = 1 << c;
			/* samples until the next envelope / rampdown event */
			int32_t *frame = 0;
			if (s->ctrl[AUDIO_ENV_RAMP_DOWN] & m) frame = &s->rampdown_frame[c];
			else if (!(s->ctrl[AUDIO_CHANNEL_ENV_MODE] & m)) frame = &s->envclk_frame[c];
			int len = n - pos;
			if (frame) {
				int32_t f = *frame;
				int until = f <= 0 ? 1 : (int)((f + s->k8 - 1) / s->k8);
				if (until < 16) until = 16;            /* batch fast envelope clocks */
				if (until < len) len = until;
			}
			/* gains */
			int32_t vol = CH(c, AUDIO_PAN_VOL) & 0x7f;
			int32_t pan = (CH(c, AUDIO_PAN_VOL) >> 8) & 0x7f;
			int32_t pl, pr;
			if (pan < 0x40) { pl = 0x7f * vol; pr = pan * 2 * vol; }
			else { pl = (0x7f - pan) * 2 * vol; pr = 0x7f * vol; }
			int32_t edd = get_edd(s, c);
			int32_t gl = (edd * pl) >> 7, gr = (edd * pr) >> 7;
			uint32_t inc = (((uint32_t)(PH(c, AUDIO_PHASE_HIGH) & 7) << 16) | PH(c, AUDIO_PHASE)) * s->k8;
			uint32_t acc = s->accum[c];
			int32_t cur = (int16_t)(CH(c, AUDIO_WAVE_DATA) ^ 0x8000);
			int32_t prev = (int16_t)(CH(c, AUDIO_WAVE_DATA_PREV) ^ 0x8000);
			int stopped = 0;
			int i = 0;
			int tm = tone_mode(s, c);
#ifdef SPU_PATHSTAT
			{ extern unsigned long spu_path[8]; spu_path[tm == 0 && !is_adpcm(s, c) && !is_adpcm36(s, c) ? 0 : is_adpcm36(s, c) ? 1 : is_adpcm(s, c) ? 2 : is_16bit(s, c) ? 3 : 4] += len; if (!(gl|gr)) spu_path[5] += len; }
#endif
			if (tm == 0 && !is_adpcm(s, c) && !is_adpcm36(s, c)) {
				/* software mode: the sample is whatever the CPU wrote into WAVE_DATA */
				int32_t v = (int16_t)(CH(c, AUDIO_WAVE_DATA) ^ 0x8000);
				CH(c, AUDIO_WAVE_DATA_PREV) = CH(c, AUDIO_WAVE_DATA);
				acc += inc * len;
				acc &= (131072u << 8) - 1;
				if (v && (gl | gr)) {
					int32_t vl = (v * gl) >> 14, vr = (v * gr) >> 14;
					for (int k = 0; k < len; k++) { acc2[2 * (pos + k)] += vl; acc2[2 * (pos + k) + 1] += vr; }
				}
				i = len;
			} else if (tm != 0 && !is_adpcm36(s, c) && s->page_ptr) {
				/* fast path; after an end marker one generic step loops/stops the channel, then back to fast */
				int mix = (gl | gr) != 0;
				/* look one page ahead so the ROM cache can provide it before it is needed */
				if (pos == 0) { uint32_t na = (get_wave_addr(s, c) + 0x800) & 0x3fffff; if (s->page_hint) s->page_hint(na); else s->page_ptr(na); }
				while (i < len) {
					adst_t st;
					int kind = is_adpcm(s, c) ? 0 : is_16bit(s, c) ? 1 : 2;
					st.acc = acc; st.inc = inc; st.addr = get_wave_addr(s, c); st.shift = s->sample_shift[c];
					st.sig = s->adpcm[c].signal; st.stp = s->adpcm[c].step; st.prev = prev; st.cur = cur;
					st.pg = s->page_ptr(st.addr);
					st.raw = st.pg ? st.pg[st.addr & 0x7ff] : SILENT_WORD;
					int got = runfns[kind][mix ? 1 + interp : 0](&st, acc2 + 2 * (pos + i), gl, gr, len - i, s->page_ptr);
					set_wave_addr(s, c, st.addr);
					s->sample_shift[c] = st.shift;
					s->adpcm[c].signal = st.sig; s->adpcm[c].step = st.stp;
					CH(c, AUDIO_WAVE_DATA_PREV) = (uint16_t)st.prev ^ 0x8000;
					CH(c, AUDIO_WAVE_DATA) = (uint16_t)st.cur ^ 0x8000;
					acc = st.acc; prev = st.prev; cur = st.cur;
					i += got;
					if (i >= len || is_adpcm36(s, c)) break;
					/* one output sample through the generic code (handles the end marker) */
					acc += inc;
					while (acc >= (131072u << 8)) {
						acc -= (131072u << 8);
						if (!fetch_step(s, c)) { stopped = 1; break; }
						prev = (int16_t)(CH(c, AUDIO_WAVE_DATA_PREV) ^ 0x8000);
						cur = (int16_t)(CH(c, AUDIO_WAVE_DATA) ^ 0x8000);
					}
					if (stopped) break;
					if (mix) {
						int32_t smp = interp ? ((prev * (0x100 - (int32_t)((acc >> 17) & 0xff))) >> 8) + ((cur * (int32_t)((acc >> 17) & 0xff)) >> 8) : cur;
						acc2[2 * (pos + i)] += (smp * gl) >> 14;
						acc2[2 * (pos + i) + 1] += (smp * gr) >> 14;
					}
					i++;
					if (!(s->ctrl[AUDIO_CHANNEL_STATUS] & m)) { stopped = 1; break; }
				}
			} else if (tm != 0 && !is_adpcm36(s, c) && s->page_ptr) {
				/* fast path: decode straight from ROM pages */
				int kind = is_adpcm(s, c) ? 0 : is_16bit(s, c) ? 1 : 2;
				uint32_t addr = get_wave_addr(s, c);
				uint32_t shift = s->sample_shift[c];
				int32_t sig = s->adpcm[c].signal, stp = s->adpcm[c].step;
				const uint16_t *pg = s->page_ptr(addr);
				uint16_t raw = pg ? pg[addr & 0x7ff] : SILENT_WORD;
				for (; i < len; i++) {
#ifdef SPU_COUNT
					{ extern unsigned long spu_outs; spu_outs++; }
#endif
					acc += inc;
					while (acc >= (131072u << 8)) {
						int32_t ns;
						if (kind == 0) {
							if (raw == 0xffff) goto slow;
							uint32_t nib = (raw >> shift) & 15;
							int st = ima_step[stp];
							int diff = st >> 3;
							if (nib & 4) diff += st;
							if (nib & 2) diff += st >> 1;
							if (nib & 1) diff += st >> 2;
							if (nib & 8) diff = -diff;
							sig += diff;
							if (sig > 32767) sig = 32767; else if (sig < -32768) sig = -32768;
							stp += ima_index_shift[nib & 7];
							if (stp > 88) stp = 88; else if (stp < 0) stp = 0;
							ns = sig;
							shift += 4;
							if (shift >= 16) {
								shift = 0; addr = (addr + 1) & 0x3fffff;
								if (!(addr & 0x7ff)) pg = s->page_ptr(addr);
								raw = pg ? pg[addr & 0x7ff] : SILENT_WORD;
							}
						} else if (kind == 1) {
							if (raw == 0xffff) goto slow;
							ns = (int16_t)(raw ^ 0x8000);
							addr = (addr + 1) & 0x3fffff;
							if (!(addr & 0x7ff)) pg = s->page_ptr(addr);
							raw = pg ? pg[addr & 0x7ff] : SILENT_WORD;
						} else {
							uint16_t r8 = shift ? (raw & 0xff00) : (uint16_t)(raw << 8);
							r8 |= r8 >> 8;
							if (r8 == 0xffff) goto slow;
							ns = (int16_t)(r8 ^ 0x8000);
							shift += 8;
							if (shift >= 16) {
								shift = 0; addr = (addr + 1) & 0x3fffff;
								if (!(addr & 0x7ff)) pg = s->page_ptr(addr);
								raw = pg ? pg[addr & 0x7ff] : SILENT_WORD;
							}
						}
						prev = cur; cur = ns;
#ifdef SPU_COUNT
						{ extern unsigned long spu_fetches; spu_fetches++; }
#endif
						acc -= (131072u << 8);
						continue;
					slow:
						/* end marker etc: sync state and let the generic code handle it */
						set_wave_addr(s, c, addr);
						s->sample_shift[c] = shift;
						s->adpcm[c].signal = sig; s->adpcm[c].step = stp;
						CH(c, AUDIO_WAVE_DATA) = (uint16_t)cur ^ 0x8000;
						acc -= (131072u << 8);
						if (!fetch_step(s, c)) { stopped = 1; break; }
						prev = (int16_t)(CH(c, AUDIO_WAVE_DATA_PREV) ^ 0x8000);
						cur = (int16_t)(CH(c, AUDIO_WAVE_DATA) ^ 0x8000);
						addr = get_wave_addr(s, c); shift = s->sample_shift[c];
						sig = s->adpcm[c].signal; stp = s->adpcm[c].step;
						kind = is_adpcm(s, c) ? 0 : is_16bit(s, c) ? 1 : 2;
						pg = s->page_ptr(addr);
						raw = pg ? pg[addr & 0x7ff] : SILENT_WORD;
					}
					if (stopped) break;
					if (!(gl | gr)) continue;
					int32_t smp = cur;
					if (interp) {
						int32_t lf = (acc >> 17) & 0xff;
						smp = prev + (((cur - prev) * lf) >> 8);
					}
					acc2[2 * (pos + i)] += (smp * gl) >> 14;
					acc2[2 * (pos + i) + 1] += (smp * gr) >> 14;
				}
				if (!stopped) {
					set_wave_addr(s, c, addr);
					s->sample_shift[c] = shift;
					s->adpcm[c].signal = sig; s->adpcm[c].step = stp;
					CH(c, AUDIO_WAVE_DATA_PREV) = (uint16_t)prev ^ 0x8000;
					CH(c, AUDIO_WAVE_DATA) = (uint16_t)cur ^ 0x8000;
				}
			}
			for (; i < len && !stopped; i++) {
				acc += inc;
				while (acc >= (131072u << 8)) {
					acc -= (131072u << 8);
					if (!fetch_step(s, c)) { stopped = 1; break; }
					prev = (int16_t)(CH(c, AUDIO_WAVE_DATA_PREV) ^ 0x8000);
					cur = (int16_t)(CH(c, AUDIO_WAVE_DATA) ^ 0x8000);
				}
				if (stopped) break;
				int32_t smp = cur;
				if (interp) {
					int32_t lf = (acc >> 17) & 0xff;
					smp = ((prev * (0x100 - lf)) >> 8) + ((cur * lf) >> 8);
				}
				acc2[2 * (pos + i)] += (smp * gl) >> 14;
				acc2[2 * (pos + i) + 1] += (smp * gr) >> 14;
			}
			s->accum[c] = acc;
			if (stopped) break;
			pos += len;
			if (frame) {
				*frame -= (int32_t)s->k8 * len;
				int guard = 64;
				while (*frame <= 0 && (s->ctrl[AUDIO_CHANNEL_STATUS] & m) && guard--) {
					if (frame == &s->rampdown_frame[c]) {
						int32_t before = *frame;
						rampdown_tick(s, c);
						if (*frame == before) *frame += rampdown_frames(s, c);
						if (!(s->ctrl[AUDIO_ENV_RAMP_DOWN] & m)) break;
					} else {
						envelope_tick(s, c);
						*frame += envclk_frames(s, c);
					}
				}
				if (*frame <= 0) *frame = 1;
			}
		}
	}
}
