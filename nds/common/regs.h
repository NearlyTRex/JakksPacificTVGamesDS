// license:GPL-2.0+
// copyright-holders:Team Europe
/* Minimal Nintendo DS hardware register definitions (bare metal, no libnds) */
#ifndef REGS_H
#define REGS_H
#include <stdint.h>

#ifdef PC_FAKE_HW
void *fake_hw(uint32_t a);
#define HWP(a) fake_hw(a)
#else
#define HWP(a) ((void *)(a))
#endif
#define REG16(a) (*(volatile uint16_t *)HWP(a))
#define REG32(a) (*(volatile uint32_t *)HWP(a))
#define REG8(a)  (*(volatile uint8_t *)HWP(a))

/* display (ARM9) */
#define DISPCNT        REG32(0x04000000)
#define DISPSTAT       REG16(0x04000004)
#define VCOUNT         REG16(0x04000006)
#define BG0CNT         REG16(0x04000008)
#define BG1CNT         REG16(0x0400000A)
#define BG2CNT         REG16(0x0400000C)
#define BG3CNT         REG16(0x0400000E)
#define BG0HOFS        REG16(0x04000010)
#define BG0VOFS        REG16(0x04000012)
#define BG2PA          REG16(0x04000020)
#define BG2PB          REG16(0x04000022)
#define BG2PC          REG16(0x04000024)
#define BG2PD          REG16(0x04000026)
#define BG2X           REG32(0x04000028)
#define BG2Y           REG32(0x0400002C)
#define BG3PA          REG16(0x04000030)
#define BG3PB          REG16(0x04000032)
#define BG3PC          REG16(0x04000034)
#define BG3PD          REG16(0x04000036)
#define BG3X           REG32(0x04000038)
#define BG3Y           REG32(0x0400003C)
#define BLDCNT         REG16(0x04000050)
#define WIN0H          REG16(0x04000040)
#define WIN0V          REG16(0x04000044)
#define WININ          REG16(0x04000048)
#define WINOUT         REG16(0x0400004A)
#define BLDALPHA       REG16(0x04000052)
#define BLDY           REG16(0x04000054)
#define DISP3DCNT      REG16(0x04000060)
#define DISPCAPCNT     REG32(0x04000064)
#define MASTER_BRIGHT  REG16(0x0400006C)

#define DMA0SAD        REG32(0x040000B0)
#define DMA0DAD        REG32(0x040000B4)
#define DMA0CNT        REG32(0x040000B8)
#define DMA3SAD        REG32(0x040000D4)
#define DMA3DAD        REG32(0x040000D8)
#define DMA3CNT        REG32(0x040000DC)

#define TM0CNT_L       REG16(0x04000100)
#define TM0CNT_H       REG16(0x04000102)
#define TM1CNT_L       REG16(0x04000104)
#define TM1CNT_H       REG16(0x04000106)
#define TM2CNT_L       REG16(0x04000108)
#define TM2CNT_H       REG16(0x0400010A)
#define TM3CNT_L       REG16(0x0400010C)
#define TM3CNT_H       REG16(0x0400010E)

#define KEYINPUT       REG16(0x04000130)
#define EXTKEYIN       REG16(0x04000136)   /* ARM7 only */

#define IPCSYNC        REG16(0x04000180)
#define IPCFIFOCNT     REG16(0x04000184)
#define IPCFIFOSEND    REG32(0x04000188)
#define IPCFIFORECV    REG32(0x04100000)

#define IME            REG32(0x04000208)
#define IE             REG32(0x04000210)
#define IF             REG32(0x04000214)

#define VRAMCNT_A      REG8(0x04000240)
#define VRAMCNT_B      REG8(0x04000241)
#define VRAMCNT_C      REG8(0x04000242)
#define VRAMCNT_D      REG8(0x04000243)
#define VRAMCNT_E      REG8(0x04000244)
#define VRAMCNT_F      REG8(0x04000245)
#define VRAMCNT_G      REG8(0x04000246)
#define WRAMCNT        REG8(0x04000247)
#define VRAMCNT_H      REG8(0x04000248)
#define VRAMCNT_I      REG8(0x04000249)

#define POWCNT1        REG16(0x04000304)   /* ARM9 */
#define SCFG_CLK       REG16(0x04004004)   /* DSi: bit0 ARM9 133 MHz */
#define SCFG_EXT       REG32(0x04004008)   /* DSi: bit31 SCFG registers accessible */
#define SNDEXCNT       REG16(0x04004700)   /* DSi: sound output enable / mixing ratio (ARM7) */
#define POWCNT2        REG16(0x04000304)   /* ARM7 */

/* sub engine */
#define SUB_DISPCNT    REG32(0x04001000)
#define SUB_BG0CNT     REG16(0x04001008)
#define SUB_BG0HOFS    REG16(0x04001010)
#define SUB_BG0VOFS    REG16(0x04001012)
#define SUB_MASTER_BRIGHT REG16(0x0400106C)

/* 3D */
#define GXSTAT         REG32(0x04000600)
#define GXFIFO         REG32(0x04000400)
#define CLEAR_COLOR    REG32(0x04000350)
#define CLEAR_DEPTH    REG16(0x04000354)
#define ALPHA_TEST_REF REG16(0x04000340)
#define GFX_CONTROL    DISP3DCNT
#define G_MTX_MODE     REG32(0x04000440)
#define G_MTX_PUSH     REG32(0x04000444)
#define G_MTX_POP      REG32(0x04000448)
#define G_MTX_IDENTITY REG32(0x04000454)
#define G_MTX_LOAD4x4  REG32(0x04000458)
#define G_MTX_LOAD4x3  REG32(0x0400045C)
#define G_COLOR        REG32(0x04000480)
#define G_TEXCOORD     REG32(0x04000488)
#define G_VTX16        REG32(0x0400048C)
#define G_VTX10        REG32(0x04000490)
#define G_VTX_XY       REG32(0x04000494)
#define G_POLY_FORMAT  REG32(0x040004A4)
#define G_TEXIMAGE     REG32(0x040004A8)
#define G_PLTT_BASE    REG32(0x040004AC)
#define G_BEGIN        REG32(0x04000500)
#define G_END          REG32(0x04000504)
#define G_SWAP         REG32(0x04000540)
#define G_VIEWPORT     REG32(0x04000580)

/* memory */
#define BG_PALETTE     ((volatile uint16_t *)HWP(0x05000000))
#define OBJ_PALETTE    ((volatile uint16_t *)HWP(0x05000200))
#define SUB_BG_PALETTE ((volatile uint16_t *)HWP(0x05000400))
#define VRAM_MAIN_BG   ((volatile uint16_t *)HWP(0x06000000))
#define VRAM_SUB_BG    ((volatile uint16_t *)HWP(0x06200000))
#define VRAM_LCDC_A    ((volatile uint16_t *)HWP(0x06800000))
#define VRAM_LCDC_C    ((volatile uint16_t *)HWP(0x06840000))
#define VRAM_LCDC_D    ((volatile uint16_t *)HWP(0x06860000))
#define VRAM_LCDC_F    ((volatile uint16_t *)HWP(0x06890000))
#define OAM            ((volatile uint16_t *)HWP(0x07000000))

/* keys (active low in KEYINPUT) */
#define KEY_A      (1 << 0)
#define KEY_B      (1 << 1)
#define KEY_SELECT (1 << 2)
#define KEY_START  (1 << 3)
#define KEY_RIGHT  (1 << 4)
#define KEY_LEFT   (1 << 5)
#define KEY_UP     (1 << 6)
#define KEY_DOWN   (1 << 7)
#define KEY_R      (1 << 8)
#define KEY_L      (1 << 9)
#define KEY_X      (1 << 10)
#define KEY_Y      (1 << 11)

/* sound (ARM7) */
#define SOUNDCNT       REG16(0x04000500)
#define SOUNDBIAS      REG16(0x04000504)
#define SCHANNEL_CR(n)     REG32(0x04000400 + ((n) << 4))
#define SCHANNEL_SOURCE(n) REG32(0x04000404 + ((n) << 4))
#define SCHANNEL_TIMER(n)  REG16(0x04000408 + ((n) << 4))
#define SCHANNEL_REPEAT(n) REG16(0x0400040A + ((n) << 4))
#define SCHANNEL_LENGTH(n) REG32(0x0400040C + ((n) << 4))

#endif
