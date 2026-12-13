// license:GPL-2.0+
// copyright-holders:Team Europe
/* DSi SD card slot (ARM7, DSi mode only) */
#ifndef SDMMC7_H
#define SDMMC7_H
#include <stdint.h>
int sd7_available(void);
uint32_t sd7_error(void);                             /* status bits of the failing command */
int sd7_init(void);                                   /* 0 = ok, else error step */
int sd7_read(uint32_t sect, uint32_t count, void *buf);
int sd7_write(uint32_t sect, uint32_t count, const void *buf);
int sd7_writable(void);
#endif
