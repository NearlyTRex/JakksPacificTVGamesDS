// license:GPL-2.0+
// copyright-holders:Team Europe
/* Minimal libnds compatibility layer for the BlocksDS libnds DSi SD driver (unchanged apart from one removed include)
 * (tmio.twl.c, sdmmc.twl.c) on our bare-metal ARM7. Same driver code as PicoDriveTWL and every
 * other BlocksDS program; only the interrupt plumbing is supplied here. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32;
typedef volatile u8 vu8; typedef volatile u16 vu16; typedef volatile u32 vu32;
typedef volatile uint32_t vuint32;
#ifndef BIT
#define BIT(n) (1u << (n))
#endif
#define LIBNDS_ALWAYS_INLINE __attribute__((always_inline))
#ifndef static_assert
#define static_assert _Static_assert
#endif

#define REG_SCFG_EXT            (*(vu32 *)0x4004008)
#define SCFG_EXT_DMA            BIT(0)
#define SCFG_EXT_INTERRUPT      BIT(8)
#define SCFG_EXT_AES            BIT(17)
#define SCFG_EXT_SDMMC          BIT(18)
#define SCFG_EXT_SCFG_MBK_REG   BIT(31)

#define REG_AUXIE   (*(vu32 *)0x04000218)
#define REG_AUXIF   (*(vu32 *)0x0400021C)
#define IRQ_SDMMC   BIT(8)
#define IRQ_SDIO    BIT(10)

/* SD insert/remove notifications go to the ARM9 in libnds; not needed here */
#define FIFO_SYSTEM   0
#define SDMMC_INSERT  0
#define SDMMC_REMOVE  0
static inline void fifoSendValue32(int ch, u32 v) { (void)ch; (void)v; }

static inline bool isDSiMode(void) { return true; }   /* the driver is only used in DSi mode */

/* BIOS Delay, exactly as libnds swiDelay() */
static inline void swiDelay(u32 n)
{
	register u32 r0 __asm__("r0") = n;
	__asm__ volatile("swi #0x030000" : "+r"(r0) :: "r1", "r2", "r3", "r12", "lr", "memory");
}

/* Interrupts: libnds runs tmio1Isr() from the SD/MMC interrupt and waits with swiHalt().
 * We keep the ARM7's interrupts as they are and do the same thing by hand: wait for the
 * controller's interrupt flag (REG_AUXIF), then run the driver's handler and acknowledge it. */
typedef void (*VoidFn)(void);
void twl_irqSetAUX(u32 mask, VoidFn fn);
void twl_wait(void);
#define irqSetAUX(m, f)   twl_irqSetAUX((m), (f))
#define irqEnableAUX(m)   ((void)0)
#define irqDisableAUX(m)  ((void)0)
#define irqClearAUX(m)    ((void)0)
#define swiHalt()         twl_wait()

#include <nds/arm7/tmio.h>
#include <nds/arm7/sdmmc.h>
