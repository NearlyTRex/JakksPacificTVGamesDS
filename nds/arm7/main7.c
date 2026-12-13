// license:GPL-2.0+
// copyright-holders:Team Europe
/* spgds ARM7: SPG2xx sound (SPU) emulation, mixed into a DS stereo PCM stream */
#include <stdint.h>
#include "../common/regs.h"
#include "../common/ipc.h"
#include "../../core/spg_audio.h"
#include "sdmmc7.h"

#define RATE_TIMER  512                       /* sound clock divider: 16756991/512 = 32728 Hz */
#define RATE        32728
#define RING        2048                      /* samples per channel (62 ms) */
#define CHUNK       128

static spu_t spu;
uint32_t prof_acc[4];
static int16_t ring_l[RING] __attribute__((aligned(4)));
static int16_t ring_r[RING] __attribute__((aligned(4)));

static void request_page(uint32_t vp)
{
	uint32_t w = IPC->miss_wr;
	if (w != IPC->miss_rd && IPC->miss_req[(w - 1) & 15] == vp) return;   /* just asked */
	if (w - IPC->miss_rd >= 16) return;
	IPC->miss_req[w & 15] = vp;
	IPC->miss_wr = w + 1;
	IPCSYNC = (1 << 14) | (1 << 13);   /* wake the ARM9 if it sleeps (keep our IRQ enable) */
}

static uint16_t rom_read7(uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x4000) return 0;
	const uint16_t *p = IPC->rom_pages7[(a >> 11) & 0x7ff];
	if (!p) { IPC->arm7_misses++; request_page((a >> 11) & 0x7ff); return 0x8080; }   /* silence, not full scale */
	return p[a & 0x7ff];
}

static const uint16_t *page7(uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x4000) return 0;
	uint32_t vp = (a >> 11) & 0x7ff;
	const uint16_t *p = IPC->rom_pages7[vp];
	if (!p) { IPC->arm7_misses++; request_page(vp); }
	else if (!(IPC->ref7[vp >> 5] & (1u << (vp & 31)))) IPC->ref7[vp >> 5] |= 1u << (vp & 31);
	return p;
}

/* look-ahead: ask for a page before it is needed (not a miss yet) */
static void page_hint7(uint32_t a)
{
	a &= 0x3fffff;
	if (a < 0x4000) return;
	uint32_t vp = (a >> 11) & 0x7ff;
	if (!IPC->rom_pages7[vp]) request_page(vp);
}

static uint32_t samples_played(void)
{
	uint16_t hi, lo, hi2;
	do { hi = TM1CNT_L; lo = TM0CNT_L; hi2 = TM1CNT_L; } while (hi != hi2);
	(void)lo;
	return hi;     /* 16 bit sample counter (cascade) */
}

/* DSi SD card requests from the ARM9 */
static void service_sd(void)
{
	uint32_t c = IPC->sd_cmd;
	if (!c) return;
	int r = 0;
	if (c == 1) { r = sd7_init(); IPC->sd_flags = r ? sd7_error() : (sd7_writable() ? 1 : 0); }
	else if (c == 2) r = sd7_read(IPC->sd_sect, IPC->sd_count, IPC->sd_buf);
	else if (c == 3) r = sd7_write(IPC->sd_sect, IPC->sd_count, IPC->sd_buf);
	IPC->sd_res = r;
	IPC->sd_cmd = 0;
	IPCSYNC = (1 << 14) | (1 << 13);     /* tell the ARM9 */
}

static void process_queue(void)
{
	uint32_t rd = IPC->rd, wr = IPC->wr;
	while (rd != wr) {
		uint32_t e = IPC->queue[rd & (IPC_QUEUE_SIZE - 1)];
		spu_write(&spu, e >> 16, e & 0xffff);
		rd++;
	}
	IPC->ch_status = spu.ctrl[AUDIO_CHANNEL_STATUS];
	IPC->ch_stop = spu.ctrl[AUDIO_CHANNEL_STOP];
	IPC->ch_enable = spu.ctrl[AUDIO_CHANNEL_ENABLE];
	IPC->rd = rd;
}

/* ------------------------------------------------------------------ leaving the program
 * Exactly as libnds does it, so that every launcher's bootstub works:
 * - With a bootstub, the ARM9 runs its ARM9 reboot code. That copies the launcher's loader to VRAM,
 *   stores the loader address at 0x02FFFE34 and sends 0x0C04000C (FIFO_ARM9_REQUESTS_ARM7_RESET) through the
 *   IPC FIFO; libnds' ARM7 answers with an IPCSYNC handshake and a BIOS SoftReset into that address.
 * - Without one (IPC->exit_req): systemReboot() on a DSi (I2C power controller) and systemShutDown(). */
#define I2CDATA   (*(volatile uint8_t *)0x04004500)
#define I2CCNT    (*(volatile uint8_t *)0x04004501)
#define SPICNT    REG16(0x040001C0)
#define SPIDATA   REG16(0x040001C2)

static void bios_delay(uint32_t n)
{
	register uint32_t r0 __asm__("r0") = n;
	__asm__ volatile("swi #0x030000" : "+r"(r0) :: "r1", "r2", "r3", "r12", "lr", "memory");
}
/* libnds i2c.twl.c, i2cWriteRegister() for the power controller (device 0x4A) */
static void i2c_wait(void) { while (I2CCNT & 0x80) ; }
static int i2c_result(void) { i2c_wait(); return (I2CCNT >> 4) & 1; }
static void i2c_delay(void) { i2c_wait(); bios_delay(0x180); }
static int i2c_write_pm(uint8_t reg, uint8_t data)
{
	for (int i = 0; i < 8; i++) {
		i2c_wait();
		I2CDATA = 0x4A; I2CCNT = 0x80 | 0x40 | 0x02;                 /* select device */
		if (i2c_result()) {
			i2c_delay();
			I2CDATA = reg; I2CCNT = 0x80 | 0x40;                       /* select register */
			if (i2c_result()) {
				i2c_delay();
				I2CDATA = data;
				I2CCNT = 0x00 | 0x80 | 0x40;                           /* i2cStop(WRITE) with delay */
				i2c_delay();
				I2CCNT = 0x80 | 0x40 | 0x04 | 0x01;
				if (i2c_result()) return 1;
			}
		}
		I2CCNT = 0x80 | 0x40 | 0x01 | 0x04;
	}
	return 0;
}
/* libnds writePowerManagement(PM_CONTROL_REG, PM_SYSTEM_PWR): power off */
static void spi_wait(void) { while (SPICNT & 0x80) ; }
static void power_off(void)
{
	spi_wait();
	SPICNT = 0x8000 | 0x0800 | 0x0002;   /* enable, power management, continuous, 1 MHz */
	SPIDATA = 0x00; spi_wait();          /* register 0 (control) */
	SPICNT = 0x8000 | 0x0002;
	SPIDATA = 0x40; spi_wait();          /* bit 6: system power off */
	SPICNT = 0;
}

static void sound_silence(void)
{
	SOUNDCNT = 0;
	for (int i = 0; i < 16; i++) SCHANNEL_CR(i) = 0;
}

static void service_exit(void)
{
	/* ARM9 bootstub reset request through the FIFO */
	while (!(IPCFIFOCNT & 0x0100)) {                /* receive FIFO not empty */
		uint32_t v = IPCFIFORECV;
		if (v == 0x0C04000Cu) {
			sound_silence();
			IPCSYNC = 0x100;                         /* libnds fifosystem.c: sync both CPUs, then reset */
			while ((IPCSYNC & 0x0f) != 1) ;
			IPCSYNC = 0;
			/* libnds swiSoftReset() for the ARM7: IME = 0, continue at [0x02FFFE34] (the loader the bootstub
			 * placed). Not the BIOS SoftReset: in DSi mode that doesn't use 0x02FFFE34 (16 MB, no 4 MB mirror). */
			__asm__ volatile(
				"mov	r0, #0x04000000\n\t"
				"str	r0, [r0, #0x208]\n\t"
				"ldr	r0, =0x02FFFE34\n\t"
				"ldr	r0, [r0]\n\t"
				"bx	r0\n\t"
				".ltorg" ::: "r0", "memory");
		}
	}
	if (IPC->exit_req) {
		sound_silence();
		if (IPC->exit_req == 2) {                    /* DSi / 3DS: reboot */
			i2c_write_pm(0x70, 1);                   /* I2CREGPM_RESETFLAG */
			i2c_write_pm(0x11, 1);                   /* I2CREGPM_PWRCNT */
			bios_delay(20 * 0x20BA);
		}
		power_off();
		for (;;) ;
	}
}

/* credits music: one hardware channel playing a looped 16-bit PCM buffer from main RAM */
static void service_music(void)
{
	uint32_t c = IPC->music_cmd;
	if (!c) return;
	if (c == 3) {                                   /* volume only (fade) */
		SCHANNEL_CR(2) = (SCHANNEL_CR(2) & ~127u) | (IPC->music_vol & 127);
		IPC->music_cmd = 0;
		return;
	}
	SCHANNEL_CR(2) = 0;
	if (c == 1) {
		SCHANNEL_SOURCE(2) = (uint32_t)IPC->music_src;
		SCHANNEL_TIMER(2) = (uint16_t)(0x10000 - IPC->music_timer);
		SCHANNEL_REPEAT(2) = 0;
		SCHANNEL_LENGTH(2) = IPC->music_len / 4;
		SCHANNEL_CR(2) = (IPC->music_vol & 127) | (64u << 16) | (1u << 27) | (1u << 29) | (1u << 31);   /* center, loop, PCM16, start */
	}
	IPC->music_cmd = 0;
}

int main(void)
{
	while (IPC->arm7_cmd != IPC_MAGIC) ;
	IPCFIFOCNT = 0x8000 | 0x4000 | 0x0400 | 0x0008;   /* FIFO on (as libnds), ack errors, receive IRQ, clear send FIFO */

	POWCNT2 |= 1;                 /* sound on */
	SNDEXCNT = (SNDEXCNT & 0x2000) | 0x8008;   /* DSi mode: DS sound output on, 100% NTR; keep the launcher's I2S rate (the codec is set up for it); ignored on a DS */
	SOUNDCNT = 0x807F;
	SOUNDBIAS = 0x200;

	spu.read = rom_read7;
	spu.page_ptr = page7;
	spu.page_hint = page_hint7;
	spu_reset(&spu, RATE);
	for (int i = 0; i < RING; i++) ring_l[i] = ring_r[i] = 0;

	/* two PCM16 channels looping over the rings */
	SCHANNEL_CR(0) = 0; SCHANNEL_CR(1) = 0;
	SCHANNEL_SOURCE(0) = (uint32_t)ring_l;
	SCHANNEL_SOURCE(1) = (uint32_t)ring_r;
	SCHANNEL_TIMER(0) = (uint16_t)(0x10000 - RATE_TIMER);
	SCHANNEL_TIMER(1) = (uint16_t)(0x10000 - RATE_TIMER);
	SCHANNEL_REPEAT(0) = 0; SCHANNEL_REPEAT(1) = 0;
	SCHANNEL_LENGTH(0) = RING * 2 / 4;
	SCHANNEL_LENGTH(1) = RING * 2 / 4;

	/* sample counter: TM0 overflows once per sample, TM1 counts */
	TM0CNT_H = 0; TM1CNT_H = 0;
	TM0CNT_L = (uint16_t)(0x10000 - RATE_TIMER * 2);
	TM1CNT_L = 0;
	TM1CNT_H = 0x84;
	uint32_t ctrl = (1u << 31) | (1u << 29) | (1u << 27) | 127;   /* start, PCM16, loop, vol 127 */
	SCHANNEL_CR(0) = ctrl | (0 << 16);
	SCHANNEL_CR(1) = ctrl | (127u << 16);
	TM0CNT_H = 0x80;

	/* TM2: ~1 kHz wake-up tick. The ARM7 sleeps (BIOS Halt) between ticks instead of spinning:
	   a busy ARM7 loop polling the IPC block in main RAM steals the main memory bus from the ARM9. */
	TM3CNT_H = 0;
	TM2CNT_H = 0;
	TM2CNT_L = (uint16_t)(0x10000 - 512);   /* 33.51 MHz / 64 / 512 = 1023 Hz */
	TM2CNT_H = 0x80 | 0x40 | 0x01;          /* start, irq, F/64 */
	IME = 0;                                /* no handler: Halt still ends on (IE & IF) */
	IE = (1u << 5) | (1u << 16) | (1u << 18);   /* timer 2, IPC sync (SD requests from the ARM9), IPC FIFO (exit) */
	IPCSYNC = 1 << 14;
	IF = ~0u;

	uint32_t wpos = 0;            /* samples written (mod 65536 like the counter) */
	uint32_t busy = 0, total = 0;
	for (;;) {
		service_sd();
		service_exit();
		service_music();
		if (IPC->reset_req != IPC->reset_ack) {
			IPC->rd = IPC->wr;                      /* drop pending writes */
			spu_reset(&spu, RATE);
			IPC->ch_status = IPC->ch_stop = IPC->ch_enable = 0;
			IPC->reset_ack = IPC->reset_req;
		}
		uint32_t play = samples_played();
		uint32_t ahead = (wpos - play) & 0xffff;
		if (ahead > RING) { wpos = play & ~(CHUNK - 1); ahead = 0; IPC->underruns++; }    /* underrun: resync (chunk aligned) */
		if (ahead + CHUNK <= RING - CHUNK) {
			uint32_t t0 = samples_played();
			process_queue();
			uint32_t p = wpos & (RING - 1);          /* CHUNK divides RING: the chunk is contiguous */
			if (IPC->mute) { for (int i = 0; i < CHUNK; i++) ring_l[p + i] = ring_r[p + i] = 0; }
			else {
				/* sound off: still mixed, so samples end at the right time (games wait for that), but silent */
				spu_mix_split(&spu, ring_l + p, ring_r + p, CHUNK);
				if (IPC->sound_off) for (int i = 0; i < CHUNK; i++) ring_l[p + i] = ring_r[p + i] = 0;
			}
			IPC->dbg[2] = spu.ctrl[AUDIO_CHANNEL_STATUS];
			wpos = (wpos + CHUNK) & 0xffff;
			busy += (samples_played() - t0) & 0xffff;
			total += CHUNK;
			if (total >= RATE) { IPC->arm7_load = busy * 1000 / total; busy = total = 0; }
			continue;                               /* more to mix? */
		}
		if (!IPC->mute) process_queue();
		IPC->arm7_alive++;
		IPC->keys_ext = EXTKEYIN;
		/* sleep until the next tick */
		IF = (1u << 5) | (1u << 16) | (1u << 18);
		if (IPC->sd_cmd || IPC->music_cmd || IPC->exit_req || !(IPCFIFOCNT & 0x0100)) continue;
		__asm__ volatile("swi #0x060000" ::: "r0", "r1", "r2", "r3", "r12", "lr", "memory");
	}
}
