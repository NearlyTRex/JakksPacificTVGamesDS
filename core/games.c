// license:GPL-2.0+
// copyright-holders:Ryan Holtz, David Haywood, Team Europe
// game data derived from MAME's JAKKS drivers (BSD-3-Clause, see LICENSE-MAME-BSD.txt)
/* Game table. Input layouts follow MAME's INPUT_PORTS definitions. */
#include <string.h>
#include "games.h"
#include "spg.h"

#define DP 0x8000, 0x4000, 0x2000, 0x1000
#define NODP 0, 0, 0, 0
/*                               up..right  a       b       x       y       l       r       start */
static const inmap_t in_jakks  = { DP,      0x0800, 0x0400, 0,      0,      0,      0,      0x0020 };
static const inmap_t in_c3     = { DP,      0x0800, 0x0400, 0x0200, 0,      0,      0,      0x0020 };
static const inmap_t in_batman = { DP,      0x0800, 0x0200, 0x0100, 0,      0,      0,      0x0400 };
static const inmap_t in_dond   = { DP,      0x0100, 0x0200, 0,      0,      0,      0,      0x0020 };
static const inmap_t in_avtr   = { DP,      0x0400, 0x0200, 0,      0,      0,      0,      0x0020 };
static const inmap_t in_xmen   = { DP,      0x0800, 0x0400, 0x0200, 0,      0,      0,      0x0100 };
static const inmap_t in_supm   = { DP,      0x0800, 0x0200, 0,      0,      0,      0,      0x0400 };
static const inmap_t in_spdv   = { DP,      0x0800, 0x0400, 0,      0,      0,      0,      0x0100 };
static const inmap_t in_one    = { DP,      0x0800, 0,      0,      0,      0,      0,      0x0020 };
static const inmap_t in_mk     = { DP,      0x0800, 0x0400, 0x0200, 0x0100, 0x0040, 0x0080, 0x0020 };
static const inmap_t in_mpac   = { DP,      0x0200, 0x0800, 0,      0,      0,      0,      0x0400 };
static const inmap_t in_sesa   = { NODP,    0x0800, 0x0400, 0,      0,      0,      0,      0x0020 };
static const inmap_t in_sith   = { NODP,    0x0400, 0x0800, 0,      0,      0,      0,      0x0020 };
static const inmap_t in_stick1 = { NODP,    0x0800, 0,      0,      0,      0,      0,      0x0020 };
static const inmap_t in_cc     = { DP,      0x0800, 0x0400, 0x0200, 0x0100, 0,      0,      0 };
static const inmap_t in_gkr    = { DP,      0x0800, 0x0400, 0x0200, 0x0100, 0,      0,      0x0020 };
static const inmap_t in_tvt    = { NODP,    0x0800, 0x0800, 0,      0,      0,      0,      0 };   /* the pad's button */
static const inmap_t in_tvts   = { NODP,    0x0800, 0,      0x0800, 0,      0,      0,      0 };   /* Spider-Man: B/Y tap the pad */
static const inmap_t in_dpr    = { DP,      0x0200, 0x0100, 0,      0,      0,      0,      0x0020 };

#define STD   MAP_2M, EEP_24C04, ADC_NONE, 0, 0, 0, 0x0008, 0
#define STD_NOEEP MAP_2M, EEP_NONE, ADC_NONE, 0, 0, 0, 0x0008, 0
#define GKR1  MAP_1M, EEP_24C16, ADC_NONE, 1, 0, 0, 0xfffe, 0   /* jak_gkr_i2c inputs: dips all off */
#define SHARP(pal) MAP_1M, EEP_NONE, ADC_NONE, 0, pal, 1, 0x0008, 0xffff   /* Sharp Cookie (spg2xx_jakks_sharp) */
#define TVT   MAP_2M, EEP_24C04, ADC_NONE, 0, 0, 0, 0xf7fe, 0      /* TV Touch: touchpad on SPI (spg.c), button on port C */
#define GKR1N MAP_1M, EEP_NONE,  ADC_NONE, 1, 0, 1, 0xffff, 0   /* jak_gkr without EEPROM */

/* Retro Arcade featuring Pac-Man: main() at 0B8414 ends with "call 0AEF1B" (the front end); 0B842F is the
   low word of the call target, 0x90d8 makes it "call 0A90D8" (the development menu) */
static const uint32_t patch_rapmh[] = { 0x0b842f, 0x90d8, 0, 0 };

const game_t game_table[] = {
	/* GameKeys: the key ROM replaces the unit's ROM (MAME jakks_gamekey); configuration of the unit it plugs into */
	{ "jak_gk_pacbosrx", "Ms. Pac-Man GameKey: Pac-Man, Bosconian & Rally-X", MAP_1M, EEP_24C04, ADC_DIAL, 1, 0, 0, 0x0008, 0, &in_mpac, 0, 1, "jak_mpac" },
	{ "jak_gk_nrxdig", "Ms. Pac-Man GameKey: New Rally-X & Dig Dug", MAP_1M, EEP_24C04, ADC_DIAL, 1, 0, 0, 0x0008, 0, &in_mpac, 0, 1, "jak_mpac" },
	{ "jak_gk_sbwlgoof", "Disney GameKey: Sports Bowling & Goofy's Underwater Adventure", MAP_1M, EEP_24C04, ADC_NONE, 1, 0, 0, 0xfffe, 0, &in_gkr, 0, 1, "jak_disn" },
	{ "jak_gk_stenfchs", "Disney GameKey: Sports Tennis & Face Chase", MAP_1M, EEP_24C04, ADC_NONE, 1, 0, 0, 0xfffe, 0, &in_gkr, 0, 1, "jak_disn" },
	{ "jak_gk_stenfcha", "Disney GameKey: Sports Tennis, Face Chase & Riches of Agrabah", MAP_1M, EEP_24C04, ADC_NONE, 1, 0, 0, 0xfffe, 0, &in_gkr, 0, 1, "jak_disn" },
	{ "jak_gk_snowwhit", "Disney Princess GameKey: Snow White - Memory Chase & Rescue Race", MAP_1M, EEP_NONE, ADC_NONE, 1, 0, 1, 0x0009, 0, &in_dpr, 0, 1, "jak_dpr" },
	{ "jak_gk_dora", "Nicktoons GameKey: Dora - Soccer Shootout & Star Mountain", GKR1N, &in_gkr, 0, 1, "jak_dora" },
	{ "jak_gk_volbird", "Nicktoons GameKey: Volleyball & Birdie Putt", MAP_1M, EEP_24C04, ADC_NONE, 1, 0, 0, 0xfffe, 0, &in_gkr, 0, 1, "jak_nick" },
	{ "jak_gk_popsnow", "Nicktoons GameKey: SpongeBob Sponge Pop & Snowball Showdown", MAP_1M, EEP_24C04, ADC_NONE, 1, 0, 0, 0xfffe, 0, &in_gkr, 0, 1, "jak_nick" },
	{ "jak_gk_bcatdoc", "Spider-Man GameKey: Black Cat & Doc Ock", MAP_1M, EEP_24C04, ADC_NONE, 1, 0, 0, 0xfffe, 0, &in_gkr, 0, 1, "jak_spdm" },
	{ "jak_gk_tdyoda", "Star Wars GameKey: Turret Defense & Yoda's Escape", MAP_2M, EEP_24C04, ADC_STICK_SW, 1, 0, 0, 0x0008, 0, &in_sith, 0, 1, "jak_sith" },
	{ "jak_gk_sweet", "Winnie the Pooh GameKey: Sweet as Honey", MAP_1M, EEP_NONE, ADC_STICK_WP, 1, 0, 1, 0x0008, 0, &in_stick1, 0, 1, "jak_pooh" },
	/* Sharp Cookie (Child Guidance) */
	{ "jsc_thom",  "Thomas & Friends: Learning Circus Express (UK)",  SHARP(1), &in_one, 0 },
	{ "jsc_thomu", "Thomas & Friends: Learning Circus Express (US)",  SHARP(0), &in_one, 0 },
	{ "jsc_spid",  "Amazing Spider-Man: Great Math Caper",            SHARP(0), &in_one, 0 },
	{ "jsc_gdg",   "Go, Diego, Go! Aztec ABC Adventure",              SHARP(1), &in_one, 0 },
	{ "jsc_dora",  "Dora the Explorer: Dora Saves the Mermaids",      SHARP(1), &in_one, 0 },
	{ "jsc_sdoo",  "Scooby-Doo! and the Pirate's Puzzles",            SHARP(1), &in_one, 0 },
	/* TV Touch Games */
	{ "tvtchsw",   "TV Touch: Star Wars Original Trilogy",            TVT, &in_tvt, 0, 0, 0, 1 },
	{ "tvtchspd",  "TV Touch: Spider-Man in Villain Round-Up",        TVT, &in_tvts, 0, 0, 0, 1 },
	{ "tvtchsb",   "TV Touch: SpongeBob Jellyfish Dodge",             TVT, &in_tvt, 0, 0, 0, 1 },
	{ "jak_1vs",   "1 vs. 100",                                   STD, &in_c3, 0 },
	{ "jak_pacg",  "Arcade Gold featuring Pac-Man",               STD, &in_one, 0 },
	{ "jak_5thg",  "Are You Smarter than a 5th Grader?",          STD, &in_jakks, 0 },
	{ "jak_avtr",  "Avatar: The Last Airbender",                  STD, &in_avtr, 0 },
	{ "jak_capc",  "Capcom 3-in-1",                               MAP_1M, EEP_24C16, ADC_NONE, 1, 0, 0, 0x0008, 0, &in_cc, 0 },
	{ "jak_care",  "Care Bears",                                  MAP_1M, EEP_NONE, ADC_STICK_WP, 1, 0, 1, 0x0008, 0, &in_stick1, 0 },
	{ "jak_cind",  "Cinderella: Once Upon a Midnight",            STD, &in_one, 0 },
	{ "jak_dond",  "Deal or No Deal",                             STD, &in_dond, 0 },
	{ "jak_disn",  "Disney",                                      GKR1N, &in_gkr, 0 },
	{ "jak_disf",  "Disney Friends",                              GKR1, &in_gkr, 0 },
	{ "jak_dpr",   "Disney Princess",                             MAP_1M, EEP_24C16, ADC_NONE, 1, 0, 0, 0x0008, 0, &in_dpr, 0 },
	{ "jak_dpma",  "Disney Princess Magical Adventures",          STD_NOEEP, &in_one, 0 },
	{ "jak_dprs",  "Disney Princesses",                           MAP_1M, EEP_24C16, ADC_NONE, 1, 0, 0, 0x0008, 0, &in_dpr, 0 },
	{ "jak_pix",   "Disney-Pixar Classics",                       STD, &in_jakks, 0 },
	{ "jak_dwa",   "Dora the Explorer: Dora's World Adventure",   STD, &in_jakks, 0 },
	{ "jak_dora",  "Dora the Explorer: Nursery Rhyme Adventure",  GKR1N, &in_gkr, 0 },
	{ "jak_dorr",  "Dora the Explorer: Race to Play Park",        GKR1, &in_gkr, 0 },
	{ "jak_dbz",   "Dragon Ball Z",                               GKR1, &in_gkr, 0 },
	{ "jak_dwmn",  "DreamWorks Movie Night",                      MAP_2M, EEP_24C04, ADC_NONE, 0, 0, 0, 0x0008, 0, &in_jakks, 0 },
	{ "jak_dwmno", "DreamWorks Movie Night (test program)",       STD, &in_jakks, 0 },
	{ "jak_fan4",  "Fantastic Four",                              GKR1, &in_gkr, 0 },
	{ "jak_gdg",   "Go, Diego, Go! Rainforest Animal Rescue",     STD_NOEEP, &in_one, 0 },
	{ "jak_hmbb",  "Hannah Montana: Best of Both Worlds",         MAP_HMBB, EEP_24C16, ADC_NONE, 0, 0, 0, 0x0008, 0, &in_jakks, 0 },
	{ "jak_hm1m",  "Hannah Montana: One in a Million",            STD, &in_jakks, 0 },
	{ "jak_hsm",   "High School Musical",                         STD, &in_jakks, 0 },
	{ "jak_jpdy",  "Jeopardy!",                                   STD, &in_c3, 0 },
	{ "jak_just",  "Justice League",                              GKR1, &in_gkr, 0 },
	{ "jak_marv",  "Marvel Heroes: Ultimate Action",              STD, &in_jakks, 0 },
	{ "jak_mk",    "Mortal Kombat",                               MAP_MK, EEP_NONE, ADC_NONE, 0, 0, 1, 0x9000, 0, &in_mk, 0 },
	{ "jak_mpac",  "Ms. Pac-Man Collection 5-in-1 (Game-Key)",    MAP_1M, EEP_24C16, ADC_DIAL, 1, 0, 0, 0x0008, 0, &in_mpac, 0 },
	{ "jak_mpaco", "Ms. Pac-Man Collection 5-in-1 (2004)",        MAP_1M, EEP_NONE, ADC_DIAL, 0, 0, 1, 0x0008, 0, &in_mpac, 0 },
	{ "jak_mpacq", "Ms. Pac-Man Collection 7-in-1 (QVC)",         MAP_1M, EEP_24C04, ADC_DIAL, 0, 0, 0, 0x0008, 0, &in_mpac, 0 },
	{ "jak_mpacw", "Ms. Pac-Man Collection 7-in-1 (wireless)",    MAP_1M, EEP_24C04, ADC_DIAL, 0, 0, 0, 0x0008, 0, &in_mpac, 0 },
	{ "jak_nick",  "Nicktoons",                                   GKR1, &in_gkr, 0 },
	{ "jak_ntsc",  "Nicktoons Summer Camp",                       STD, &in_one, 0 },
	{ "jak_potc",  "Pirates of the Caribbean: Islands of Fortune", STD, &in_jakks, 0 },
	{ "jak_powr",  "Power Rangers S.P.D.",                        STD, &in_jakks, 0 },
	{ "jak_rapm",  "Retro Arcade featuring Pac-Man",              MAP_2M, EEP_24C04, ADC_DIAL, 0, 0, 0, 0x0008, 0, &in_mpac, 0 },
	/* the same ROM: main() calls the unused development menu at 0A90D8 instead of the normal front end (0AEF1B);
	   it has Ms. Pac-Man and Jr. Pac-Man besides the 12 games of the normal menu */
	{ "jak_rapmh", "Retro Arcade: hidden menu (Jr. & Ms. Pac-Man)", MAP_2M, EEP_24C04, ADC_DIAL, 0, 0, 0, 0x0008, 0, &in_mpac, 0, 0, 0, 0, "jak_rapm", patch_rapmh },
	{ "jak_sdoo",  "Scooby-Doo! and the Mystery of the Castle",   MAP_2M, EEP_24C16, ADC_NONE, 1, 0, 0, 0xfffe, 0, &in_jakks, 0 },
	{ "jak_sesa",  "Sesame Street Beat",                          MAP_2M, EEP_NONE, ADC_NONE, 0, 1, 1, 0x0000, 0, &in_sesa, 0 },
	{ "jak_shrk",  "Shrek (also featuring Over the Hedge)",       STD, &in_jakks, 0 },
	{ "jak_slpb",  "Sleeping Beauty: Tales of Enchantment",       STD, &in_one, 0 },
	{ "jak_spdm",  "Spider-Man",                                  GKR1, &in_gkr, 0 },
	{ "jak_spd3",  "Spider-Man 3",                                STD, &in_c3, 0 },
	{ "jak_sbjd",  "SpongeBob SquarePants: Jellyfish Dodge",      STD, &in_jakks, 0 },
	{ "jak_sbfc",  "SpongeBob SquarePants: The Fry Cook Games",   GKR1, &in_gkr, 0 },
	{ "jak_sith",  "Star Wars: Revenge of the Sith",              MAP_2M, EEP_24C16, ADC_STICK_SW, 1, 0, 0, 0x0008, 0, &in_sith, 0 },
	{ "jak_sithp", "Star Wars: Revenge of the Sith (prototype)",  MAP_2M, EEP_24C16, ADC_STICK_SW, 1, 0, 0, 0x0008, 0, &in_sith, 0 },
	{ "jak_swot",  "Star Wars: Original Trilogy",                 MAP_2M, EEP_24C16, ADC_STICK_SW, 1, 0, 0, 0x0008, 0, &in_sith, 0 },
	{ "jak_spac",  "Super Pac-Man Collection",                    MAP_2M, EEP_24C04, ADC_NONE, 0, 0, 0, 0x0008, 0, &in_mpac, 0 },
	{ "jak_supm",  "Superman in Super Villain Showdown",          STD, &in_supm, 0 },
	{ "jak_spdv",  "The Amazing Spider-Man in Villain Round-Up",  STD, &in_spdv, 0 },
	{ "jak_batm",  "The Batman",                                  STD, &in_batman, 0 },
	{ "jak_ctah",  "The Cheetah Girls: Passport to Fame",         STD, &in_jakks, 0 },
	{ "jak_wall",  "WALL-E",                                      STD, &in_jakks, 0 },
	{ "jak_wof",   "Wheel of Fortune",                            MAP_1M, EEP_24C16, ADC_NONE, 1, 0, 0, 0x0008, 0, &in_jakks, 0 },
	{ "jak_wof2",  "Wheel of Fortune: 2nd Edition",               MAP_2M, EEP_24C04, ADC_NONE, 0, 0, 0, 0x0008, 0x0003, &in_jakks, 0 },
	{ "jak_pooh",  "Winnie the Pooh: Piglet's Special Day",       MAP_1M, EEP_NONE, ADC_STICK_WP, 1, 0, 1, 0x0008, 0, &in_stick1, 0 },
	{ "jak_wwe",   "WWE",                                         GKR1, &in_gkr, 0 },
	{ "jak_xmen",  "X-Men: Mutant Reign",                         STD, &in_xmen, 0 },
	{ "jak_xmenp", "X-Men: Mutant Reign (prototype)",             STD, &in_xmen, 0 },
};
const int game_count = sizeof(game_table) / sizeof(game_table[0]);

const game_t *game_find(const char *id)
{
	for (int i = 0; i < game_count; i++) if (!strcmp(game_table[i].id, id)) return &game_table[i];
	return 0;
}

void game_patch(const game_t *g, uint32_t base, uint16_t *p, uint32_t n)
{
	if (!g->patch) return;
	for (const uint32_t *q = g->patch; q[0] || q[1]; q += 2)
		if (q[0] >= base && q[0] - base < n) p[q[0] - base] = (uint16_t)q[1];
}

/* TV Touch pad. The finger comes from a touch screen (absolute, 0..4095) or from the buttons:
 *  - menus and the drag games (Star Wars, SpongeBob): holding a direction puts a finger on the middle of the
 *    pad and slides it; at the edge it is lifted for a frame and put back in the middle, like on a touchpad;
 *  - Spider-Man (touch the edges to move, tap the centre to jump, double tap to swing): the D-pad holds the
 *    finger on that edge, B taps the centre, Y double-taps it.
 * START taps both top corners (pause / back in all three games). */
void game_tvt_input(const game_t *g, uint32_t keys, int touching, int tx, int ty)
{
	static int fx = 2048, fy = 2048, down, lift, tap, last;
	int edges = !strcmp(g->id, "tvtchspd");
	uint32_t pressed = keys & ~last; last = keys;
	if (keys & 8) { spg.tvt_touch = 2; down = 0; return; }
	if (touching) {
		spg.tvt_touch = 1; spg.tvt_x = tx < 0 ? 0 : tx > 4095 ? 4095 : tx; spg.tvt_y = ty < 0 ? 0 : ty > 4095 ? 4095 : ty;
		down = 0;
		return;
	}
	int dx = ((keys >> 4) & 1) - ((keys >> 5) & 1), dy = ((keys >> 7) & 1) - ((keys >> 6) & 1);
	if (edges) {
		/* taps: frames 1..6 finger on, then (double tap) 7..12 off, 13..18 on */
		if (!tap && (pressed & 0x002)) tap = 1;                /* B: tap */
		if (!tap && (pressed & 0x800)) tap = 101;              /* Y: double tap */
		if (tap) {
			int t = tap > 100 ? tap - 100 : tap, dbl = tap > 100;
			int on = t <= 6 || (dbl && t > 12);
			spg.tvt_touch = on; spg.tvt_x = 2048; spg.tvt_y = 2048;
			tap++;
			if ((!dbl && t >= 8) || (dbl && t >= 20)) tap = 0;
			return;
		}
		if (!dx && !dy) { spg.tvt_touch = 0; return; }
		spg.tvt_touch = 1; spg.tvt_x = 2048 + dx * 1750; spg.tvt_y = 2048 + dy * 1700;
		return;
	}
	if (!dx && !dy) { spg.tvt_touch = 0; down = 0; return; }
	if (lift) { lift = 0; spg.tvt_touch = 0; fx = fy = 2048; return; }
	if (!down) { down = 1; fx = fy = 2048; }
	else { fx += dx * 48; fy += dy * 48; }
	if (fx < 250 || fx > 3845 || fy < 250 || fy > 3845) lift = 1;
	spg.tvt_touch = 1; spg.tvt_x = fx; spg.tvt_y = fy;
}

/* keys: bit0 A, 1 B, 2 SELECT, 3 START, 4 RIGHT, 5 LEFT, 6 UP, 7 DOWN, 8 R, 9 L, 10 X, 11 Y (pressed = 1) */
uint16_t game_map_input(const game_t *g, uint32_t k)
{
	const inmap_t *m = g->in;
	uint16_t v = 0;
	if (k & (1 << 6)) v |= m->up;
	if (k & (1 << 7)) v |= m->down;
	if (k & (1 << 5)) v |= m->left;
	if (k & (1 << 4)) v |= m->right;
	if (k & (1 << 0)) v |= m->a;
	if (k & (1 << 1)) v |= m->b;
	if (k & (1 << 10)) v |= m->x ? m->x : m->a;     /* games with fewer buttons: X/Y act like A/B */
	if (k & (1 << 11)) v |= m->y ? m->y : m->b;
	if (k & (1 << 9)) v |= m->l;
	if (k & (1 << 8)) v |= m->r;
	if (k & (1 << 3)) v |= m->start;
	return v;
}

/* analog inputs from the D-pad */
void game_map_adc(const game_t *g, uint32_t k, uint16_t adc[4])
{
	uint16_t x = (k & (1 << 5)) ? 0x000 : (k & (1 << 4)) ? 0xfff : 0x800;
	uint16_t y = (k & (1 << 6)) ? 0x000 : (k & (1 << 7)) ? 0xfff : 0x800;
	switch (g->adc) {
	case ADC_STICK_SW: adc[0] = adc[1] = x; adc[2] = adc[3] = y; break;
	case ADC_STICK_WP: adc[0] = x; adc[2] = y; adc[1] = adc[3] = 0xfff; break;
	case ADC_DIAL: adc[0] = x; adc[1] = adc[2] = adc[3] = 0xfff; break;
	default: adc[0] = adc[1] = adc[2] = adc[3] = 0xfff; break;
	}
}
