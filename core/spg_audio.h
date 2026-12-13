// license:GPL-2.0+
// copyright-holders:Ryan Holtz, Jonathan Gevaryahu, Team Europe
/* SPG2xx SPU emulation (port of MAME spg2xx_audio, BSD-3-Clause) */
#ifndef SPG_AUDIO_H
#define SPG_AUDIO_H
#include <stdint.h>

typedef struct {
	int32_t signal, step;
} spu_adpcm_t;

typedef struct {
	uint16_t regs[0x200];
	uint16_t phase[0x200];
	uint16_t ctrl[0x400];
	uint32_t accum[16];
	int32_t  rampdown_frame[16];   /* <<8 fixed */
	int32_t  envclk_frame[16];     /* <<8 fixed */
	uint32_t envelope_addr[16];
	uint8_t  sample_shift[16];
	spu_adpcm_t adpcm[16];
	struct { uint16_t remaining, header; int16_t prev0, prev1; } a36[16];
	uint32_t k8;                   /* 70312.5*256/rate */
	uint16_t (*read)(uint32_t addr);
	const uint16_t *(*page_ptr)(uint32_t addr);   /* optional: 2048-word page containing addr */
	void (*page_hint)(uint32_t addr);             /* optional: this page will be needed soon */
} spu_t;

enum {
	AUDIO_WAVE_ADDR = 0, AUDIO_MODE = 1, AUDIO_LOOP_ADDR = 2, AUDIO_PAN_VOL = 3,
	AUDIO_ENVELOPE0 = 4, AUDIO_ENVELOPE_DATA = 5, AUDIO_ENVELOPE1 = 6, AUDIO_ENVELOPE_ADDR_HIGH = 7,
	AUDIO_ENVELOPE_ADDR = 8, AUDIO_WAVE_DATA_PREV = 9, AUDIO_ENVELOPE_LOOP_CTRL = 10,
	AUDIO_WAVE_DATA = 11, AUDIO_ADPCM_SEL = 13,
	AUDIO_PHASE_HIGH = 0, AUDIO_PHASE_ACCUM_HIGH = 1, AUDIO_TARGET_PHASE_HIGH = 2, AUDIO_RAMP_DOWN_CLOCK = 3,
	AUDIO_PHASE = 4, AUDIO_PHASE_ACCUM = 5, AUDIO_TARGET_PHASE = 6, AUDIO_PHASE_CTRL = 7,
	AUDIO_CHANNEL_ENABLE = 0, AUDIO_MAIN_VOLUME = 1, AUDIO_CHANNEL_FIQ_ENABLE = 2, AUDIO_CHANNEL_FIQ_STATUS = 3,
	AUDIO_BEAT_BASE_COUNT = 4, AUDIO_BEAT_COUNT = 5, AUDIO_ENVCLK0 = 6, AUDIO_ENVCLK0_HIGH = 7,
	AUDIO_ENVCLK1 = 8, AUDIO_ENVCLK1_HIGH = 9, AUDIO_ENV_RAMP_DOWN = 10, AUDIO_CHANNEL_STOP = 11,
	AUDIO_CHANNEL_ZERO_CROSS = 12, AUDIO_CONTROL = 13, AUDIO_COMPRESS_CTRL = 14, AUDIO_CHANNEL_STATUS = 15,
	AUDIO_WAVE_IN_L = 16, AUDIO_WAVE_IN_R = 17, AUDIO_WAVE_OUT_L = 18, AUDIO_WAVE_OUT_R = 19,
	AUDIO_CHANNEL_REPEAT = 20, AUDIO_CHANNEL_ENV_MODE = 21, AUDIO_CHANNEL_TONE_RELEASE = 22,
	AUDIO_CHANNEL_ENV_IRQ = 23, AUDIO_CHANNEL_PITCH_BEND = 24, AUDIO_SOFT_PHASE = 25, AUDIO_ATTACK_RELEASE = 26,
	AUDIO_EQ_CUTOFF10 = 27, AUDIO_EQ_CUTOFF32 = 28, AUDIO_EQ_GAIN10 = 29, AUDIO_EQ_GAIN32 = 30,
};

void spu_reset(spu_t *s, int rate);
uint16_t spu_read(spu_t *s, uint32_t off);        /* off 0..0x7ff relative to 0x3000 */
void spu_write(spu_t *s, uint32_t off, uint16_t d);
void spu_mix(spu_t *s, int16_t *out, int n);       /* stereo interleaved */
void spu_mix_mono(spu_t *s, int16_t *out, int n);
void spu_mix_fast(spu_t *s, int16_t *out, int n);
void spu_mix_split(spu_t *s, int16_t *outl, int16_t *outr, int n);

#endif
