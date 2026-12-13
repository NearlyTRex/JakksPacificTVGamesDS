/* license:GPL-2.0+ | copyright-holders:Team Europe */
OUTPUT_ARCH(arm)
ENTRY(_start)

MEMORY {
	ewram : ORIGIN = 0x02000000, LENGTH = 0x3F0000
	itcm  : ORIGIN = 0x01FF8000, LENGTH = 32K
	dtcm  : ORIGIN = 0x0B000000, LENGTH = 16K
}

__sp_irq = 0x0B003F80;
__sp_svc = 0x0B003FC0;
__sp_usr = 0x0B003F00;

SECTIONS {
	/* the first 2 KB of the ARM9 binary are the cartridge "secure area": retail-style boot paths
	   (and melonDS direct boot) overwrite them, so the code starts after it (entry 0x02000800) */
	.pad : { LONG(0x4B444A21); . = ALIGN(0x800); } > ewram
	.crt0 : { KEEP(*(.crt0)) } > ewram
	.text : { KEEP(*(.dldi)) *(.text .text.*) *(.glue_7) *(.glue_7t) } > ewram
	.rodata : ALIGN(4) { *(.rodata .rodata.*) } > ewram
	.ARM.exidx : { *(.ARM.exidx*) } > ewram
	.data : ALIGN(4) { *(.data .data.*) } > ewram

	.itcm_ram (NOLOAD) : { *(.itcm_ram) } > itcm
	.itcm : ALIGN(4) {
		__itcm_start = .;
		*(.itcm .itcm.*)
		. = ALIGN(4);
		__itcm_end = .;
	} > itcm AT > ewram
	__itcm_lma = LOADADDR(.itcm);
	.itcm_bss (NOLOAD) : ALIGN(32) { *(.itcm_bss) } > itcm

	.dtcmcpu (NOLOAD) : { *(.dtcm_cpu) } > dtcm

	.dtcm : ALIGN(4) {
		__dtcm_start = .;
		*(.dtcm .dtcm.*)
		. = ALIGN(4);
		__dtcm_end = .;
	} > dtcm AT > ewram
	__dtcm_lma = LOADADDR(.dtcm);

	.sbss (NOLOAD) : ALIGN(4) {
		__sbss_start = .;
		*(.sbss .sbss.*)
		. = ALIGN(4);
		__sbss_end = .;
	} > dtcm

	/* everything up to here is part of the binary; bss follows the load image */
	.bss (NOLOAD) : ALIGN(32) {
		__bss_start = .;
		*(.bss .bss.* COMMON)
		. = ALIGN(32);
		__bss_end = .;
	} > ewram
	__heap_start = .;
	__heap_limit = 0x023E0000;   /* DS: up to the ARM9<->ARM7 shared block (IPC) */

	/DISCARD/ : { *(.ARM.attributes) *(.comment) }
}
