// license:GPL-2.0+
// copyright-holders:Team Europe
#ifndef STORAGE_H
#define STORAGE_H
#include <stdint.h>
typedef struct { const char *method; const char *err; char gamecode[16];   /* header title (12) + game code (4) */ char path[128]; } storage_info_t;
extern storage_info_t storage_info;
/* alloc: permanent allocator for the cluster table */
int storage_init(uint8_t *(*alloc)(uint32_t));
int storage_read(uint32_t off, void *dst, uint32_t len);
int storage_write(uint32_t off, const void *src, uint32_t len);
int storage_can_write(void);
/* separate save file next to the .nds (created filled with 0xFF if missing) */
/* 0 = save file (default), 1 = profile, 2 = settings, 3 = ROM: the storage_sav_* calls act on the selected one */
void storage_file_select(int i);
int storage_sav_open(const char *name83, uint32_t size, int *created);
int storage_sav_read(uint32_t off, void *dst, uint32_t len);
int storage_sav_write(uint32_t off, const void *src, uint32_t len);
/* directories (FAT/DLDI only) */
uint32_t storage_nds_dir(void);
int storage_dir_resolve(const char *path, uint32_t *clus);
int storage_list_dir(uint32_t clus, int (*fn)(void *ctx, const char *name, int is_dir, uint32_t clus, uint32_t size), void *ctx);
/* ROM image files */
int storage_rom_open(uint32_t clus, uint32_t size);
int storage_rom_read(uint32_t off, void *dst, uint32_t len);
#endif
