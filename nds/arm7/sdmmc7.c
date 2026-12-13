// license:GPL-2.0+
// copyright-holders:Team Europe
// glue for the BlocksDS libnds DSi SD driver in nds/arm7/twl (Zlib license, Copyright (C) 2023 profi200)
/* DSi SD card slot (ARM7, DSi mode only).
 * Uses the BlocksDS libnds SD driver (unchanged apart from one removed include) (arm7/twl/tmio_twl.c, arm7/twl/sdmmc_twl.c, based on
 * dsi_sdmmc by profi200, Zlib license) - the same driver PicoDriveTWL and all BlocksDS programs use on
 * DSi and 3DS. This file only adapts it to our ARM7 (no libnds runtime, interrupts off). */
#include "twl/nds.h"
#include <nds/arm7/sdmmc.h>
#include "sdmmc7.h"

void TMIO_init(void);

/* ---- interrupt plumbing for the driver (see twl/nds.h) */
static VoidFn h_sdmmc, h_sdio;

void twl_irqSetAUX(u32 mask, VoidFn fn)
{
	if (mask & IRQ_SDMMC) h_sdmmc = fn;
	if (mask & IRQ_SDIO) h_sdio = fn;
}

/* libnds: swiHalt() until the SD/MMC interrupt, whose handler collects the controller status.
 * Here: wait for the interrupt flag (it is raised with interrupts off as well), run the same handler,
 * acknowledge the flag. If the flag doesn't come within ~2 ms, run the handler anyway (plain polling). */
void twl_wait(void)
{
	u32 f = 0;
	for (u32 g = 0; g < 20000; g++) {
		f = REG_AUXIF & (IRQ_SDMMC | IRQ_SDIO);
		if (f) break;
	}
	if (!f) f = IRQ_SDMMC;
	if ((f & IRQ_SDMMC) && h_sdmmc) h_sdmmc();
	if ((f & IRQ_SDIO) && h_sdio) h_sdio();
	REG_AUXIF = f;
}

/* ---- interface for main7.c */
static u32 last_err;
static int inited;

int sd7_available(void) { return 1; }
uint32_t sd7_error(void) { return last_err; }

int sd7_init(void)
{
	if (inited) return 0;
	/* libnds enables the controller like this when the SCFG is still open (some loaders don't) */
	if (REG_SCFG_EXT & SCFG_EXT_SCFG_MBK_REG)
		REG_SCFG_EXT |= SCFG_EXT_SDMMC | SCFG_EXT_INTERRUPT | SCFG_EXT_AES | SCFG_EXT_DMA;
	REG_AUXIF = IRQ_SDMMC | IRQ_SDIO;           /* clear stale flags */
	TMIO_init();                                 /* libnds does this at ARM7 start-up in DSi mode */
	u32 r = SDMMC_init(SDMMC_DEV_CARD);
	last_err = r;
	if (r) return (int)r;
	inited = 1;
	return 0;
}

int sd7_read(uint32_t sect, uint32_t count, void *buf)
{
	if (!inited) return 0;
	uint8_t *b = buf;
	while (count) {
		uint32_t n = count > 0x8000 ? 0x8000 : count;
		if (SDMMC_readSectors(SDMMC_DEV_CARD, sect, b, (u16)n)) return 0;
		sect += n; count -= n; b += n * 512;
	}
	return 1;
}

int sd7_write(uint32_t sect, uint32_t count, const void *buf)
{
	if (!inited) return 0;
	const uint8_t *b = buf;
	while (count) {
		uint32_t n = count > 0x8000 ? 0x8000 : count;
		if (SDMMC_writeSectors(SDMMC_DEV_CARD, sect, b, (u16)n)) return 0;
		sect += n; count -= n; b += n * 512;
	}
	return 1;
}

int sd7_writable(void)
{
	return inited && !(SDMMC_getDiskStatus(SDMMC_DEV_CARD) & SDMMC_STATUS_PROTECT);
}

/* the driver uses C11 atomics for its status word; the ARM7 (ARMv4T) has none and our ARM7 runs
 * without interrupts, so plain 32-bit loads/stores are atomic here */
u32 __atomic_load_4(const volatile void *p, int order) { (void)order; return *(const volatile u32 *)p; }
void __atomic_store_4(volatile void *p, u32 v, int order) { (void)order; *(volatile u32 *)p = v; }
