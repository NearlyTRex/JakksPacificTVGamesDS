// license:GPL-2.0+
// copyright-holders:Team Europe
/* Credits music (synthesised, see music.c) */
#ifndef MUSIC_H
#define MUSIC_H
#include <stdint.h>

#define MUSIC_TIMER 1023                      /* sound channel timer: 16756991 / 1023 = 16380 Hz */
#define MUSIC_RATE  16380
#define MUSIC_LEN   (8 * 16 * 1920)           /* 8 bars, samples (16-bit mono) */

void music_begin(void);                       /* reset the synth */
int music_render(int16_t *buf, int n);        /* render the next n samples into buf[0..MUSIC_LEN); returns samples left */
#endif
