// license:GPL-2.0+
// copyright-holders:Team Europe
#ifndef VIDEO_H
#define VIDEO_H
#include <stdint.h>
typedef struct { uint32_t cells_checked, cells_drawn, tiles_drawn, tex_converted, tex_flushes, uploads, sprites; } video_stats_t;
extern video_stats_t vstats;
void video_init(void);
void video_frame(void);    /* at emulated vblank */
void video_vblank(void);   /* during the DS vblank */
void video_reset(void);
void video_vblank_idle(void);
extern volatile int frame_pending;   /* a prepared frame waits for the next vblank */
extern volatile int video_building;
uint32_t video_stage_fill(void);   /* 0 = staging less than a quarter full */
void video_set_display(int pct, int offx, int offy);   /* pct 50..100 (100 = native, 80 = whole picture) */
#endif
