// license:GPL-2.0+
// copyright-holders:Team Europe
#ifndef RENDER_FAST_H
#define RENDER_FAST_H
#include <stdint.h>
void render_fast_begin(void);                    /* once per frame, before the lines */
const uint16_t *render_fast_line(int scanline);  /* 320 pixels: 15-bit colour, bit 15 = nothing drawn */
/* render from copies of RAM (0x2800 words), video RAM (0x1800) and the video registers (0x100) instead of
 * the live state (all 0 = live state again) */
void render_fast_source(const uint16_t *ram, const uint16_t *vram, const uint16_t *vregs);
#endif
