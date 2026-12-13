// license:GPL-2.0+
// copyright-holders:Team Europe
/* ARM9 <-> ARM7 shared state, lives in main RAM; ARM9 accesses it through the uncached mirror */
#ifndef IPC_H
#define IPC_H
#include <stdint.h>

#define IPC_QUEUE_SIZE 4096   /* audio register writes (power of two) */
#define IPC_MAGIC 0x5350475Au

typedef struct {
	/* ARM9 -> ARM7 */
	volatile uint32_t queue[IPC_QUEUE_SIZE];   /* (offset << 16) | data */
	volatile uint32_t wr;                      /* write sequence (monotonic) */
	volatile uint32_t arm7_cmd;                /* IPC_MAGIC once initialised */
	volatile uint32_t volume;                  /* 0..127 */
	volatile uint32_t mute;                    /* output silence, SPU frozen */
	volatile uint32_t reset_req, reset_ack;    /* SPU reset handshake (new game) */
	/* ARM7 -> ARM9 */
	volatile uint32_t rd;                      /* processed sequence */
	volatile uint16_t ch_status, ch_stop, ch_enable, pad0;
	volatile uint32_t arm7_load;               /* mixer load in 1/1000 */
	volatile uint32_t underruns;               /* mixer fell behind playback */
	volatile uint32_t arm7_misses;
	volatile uint32_t arm7_alive;
	volatile uint32_t dbg[4];
	volatile uint16_t keys_ext, pad1;     /* EXTKEYIN from the ARM7 (X/Y) */
	/* ARM7 -> ARM9: ROM pages the mixer needed but found unmapped */
	volatile uint16_t miss_req[16];
	volatile uint32_t miss_wr, miss_rd;
	/* ROM page table for the ARM7 (maintained by ARM9) */
	const uint16_t * volatile rom_pages7[2048];
	/* ARM7 -> ARM9: pages the mixer used recently (second chance in the page cache) */
	volatile uint32_t ref7[2048 / 32];
	/* ARM9 -> ARM7: sound switched off in the settings (channels end at once, nothing is mixed) */
	volatile uint32_t sound_off;
	/* ARM9 -> ARM7: DSi SD card requests (DSi mode). cmd: 1 init, 2 read, 3 write; the ARM7 clears it when done */
	volatile uint32_t sd_cmd, sd_sect, sd_count;
	void * volatile sd_buf;
	volatile int32_t sd_res;                   /* init: 0 ok / error step; read/write: 1 ok, 0 error */
	volatile uint32_t sd_flags;                /* bit 0: card writable */
	/* ARM9 -> ARM7: leave without a launcher bootstub: 1 = reboot (DSi) and power off, like libnds exit() */
	volatile uint32_t exit_req;
	/* ARM9 -> ARM7: credits music on sound channel 2 (16-bit PCM loop in main RAM). cmd: 1 start, 2 stop */
	volatile uint32_t music_cmd;
	const void * volatile music_src;
	volatile uint32_t music_len, music_timer, music_vol;
} ipc_t;

/* place it at a fixed address in main RAM, near the top, but below 0x023F0000: on a DS that last 64 KB is
 * 0x02FF0000-0x02FFFFFF, where the launcher keeps its bootstub and loader (the way back) and the header */
/* the same address on both CPUs (the ARM9 maps it uncached with MPU region 7); works with 4 MB and 16 MB RAM */
#define IPC_ADDR_CACHED   0x023E0000
#define IPC ((ipc_t *)IPC_ADDR_CACHED)

#endif
