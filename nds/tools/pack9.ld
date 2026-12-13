/* license:GPL-2.0+ | copyright-holders:Team Europe */
/* wraps arm9.bin (DS image, 0x02000000) and arm9i.bin (DSi image, 0x02400000, TWL segment flag 0x100000)
   into one ELF for ndstool */
OUTPUT_ARCH(arm)
ENTRY(0x02000800)
PHDRS { main PT_LOAD FLAGS(7); twl PT_LOAD FLAGS(0x100007); }
SECTIONS {
	. = 0x02000000; .text : { *arm9.bin.o(.data) } :main
	. = 0x02400000; .twl : { *arm9i.bin.o(.data) } :twl
}
