/* license:GPL-2.0+ | copyright-holders:Team Europe */
/* wraps arm7.bin (DS ARM7, 0x03800000) and arm7i.bin (DSi ARM7, 0x02E80000, TWL segment flag 0x100000)
   into one ELF for ndstool. The DS ARM7 entry (0x03800000, ntr_entry.s) jumps to the ARM7i copy in TWL mode. */
OUTPUT_ARCH(arm)
ENTRY(0x03800000)
PHDRS { main PT_LOAD FLAGS(7); twl PT_LOAD FLAGS(0x100007); }
SECTIONS {
	. = 0x03800000; .text : { *arm7.bin.o(.data) } :main
	. = 0x02E80000; .twl : { *arm7i.bin.o(.data) } :twl
}
