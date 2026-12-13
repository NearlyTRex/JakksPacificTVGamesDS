// license:GPL-2.0+
// copyright-holders:Ryan Holtz, David Haywood, Team Europe
/* Per-game machine configurations (from MAME spg2xx_jakks.cpp / spg2xx_jakks_gkr.cpp) */
#ifndef GAMES_H
#define GAMES_H
#include <stdint.h>

enum { MAP_1M = 0, MAP_2M, MAP_4M, MAP_HMBB, MAP_MK };   /* address maps (in words) */
enum { EEP_NONE = 0, EEP_24C04, EEP_24C16 };
enum { ADC_NONE = 0, ADC_STICK_SW, ADC_STICK_WP, ADC_DIAL };

typedef struct {
	uint16_t up, down, left, right;
	uint16_t a, b, x, y, l, r, start;
} inmap_t;

typedef struct {
	const char *id;          /* MAME short name, e.g. "jak_potc" */
	const char *title;       /* menu title */
	uint8_t map, eep, adc;
	uint8_t gkr;             /* Game-Key-Ready port A key handshake */
	uint8_t pal;             /* 50 Hz PAL machine */
	uint8_t no_i2c_portc;    /* port C bit0 is not the EEPROM data line */
	uint16_t p3;             /* port C input defaults (bit0 = SDA added at runtime) */
	uint16_t portb;          /* port B input */
	const inmap_t *in;
	const char *help;        /* button help shown in the UI */
	uint8_t mirror;          /* GameKey: ROM mirrors through the whole map (MAME: rom[offset & (size - 1)]) */
	const char *base;        /* GameKey: id of the unit it plugs into (0 = standalone game) */
	uint8_t in_portc;        /* buttons are read on port C (port A reads 0): TV Touch */
	const char *alias;       /* extra list entry for the ROM of this game id (same file, patched) */
	const uint32_t *patch;   /* ROM patches: pairs { word offset in the ROM file, new value }, ending with 0, 0 */
} game_t;

extern const game_t game_table[];
extern const int game_count;
const game_t *game_find(const char *id);
/* apply the game's ROM patches to the ROM words [base, base + n) held at p */
void game_patch(const game_t *g, uint32_t base, uint16_t *p, uint32_t n);

/* convert DS key bits (KEY_* layout) to SPG port A bits for the given game */
uint16_t game_map_input(const game_t *g, uint32_t keys);
void game_map_adc(const game_t *g, uint32_t keys, uint16_t adc[4]);
/* TV Touch games (in_portc): finger on the touchpad from a touch screen or the D-pad (see games.c) */
void game_tvt_input(const game_t *g, uint32_t keys, int touching, int tx, int ty);

#endif
