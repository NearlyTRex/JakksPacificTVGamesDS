// license:GPL-2.0+
// copyright-holders:Team Europe
#ifndef ROMCACHE_H
#define ROMCACHE_H
#include <stdint.h>
#include "../../core/games.h"
typedef struct { uint32_t slots, major, minor, evictions, streamed; } romcache_stats_t;
extern romcache_stats_t rc_stats;
void romcache_init(uint8_t *mem, uint32_t memlen);
/* blob_ram: whole game blob in RAM, or 0 to stream pages from storage at boff */
extern uint32_t raw_file_words;
void romcache_set_game(const game_t *g, const uint8_t *blob_ram, uint32_t boff, uint32_t blen, uint16_t *extram);
const uint16_t *rom_page_ptr(uint32_t vp);
void romcache_service_arm7(void);
int romcache_preload(uint8_t *tmp, uint32_t tmplen, void (*progress)(int pct));
uint32_t romcache_rom_pages(void);
void romcache_prefetch(uint32_t a);
#endif
