/* license:GPL-2.0+ | copyright-holders:Team Europe */
OUTPUT_ARCH(arm)
ENTRY(_start)
MEMORY { iwram : ORIGIN = 0x03800000, LENGTH = 0xF000 }
SECTIONS {
	.crt0 : { KEEP(*(.crt0)) } > iwram
	.text : { *(.text .text.*) *(.glue_7) *(.glue_7t) } > iwram
	.rodata : ALIGN(4) { *(.rodata .rodata.*) } > iwram
	.ARM.exidx : { *(.ARM.exidx*) } > iwram
	.data : ALIGN(4) { *(.data .data.*) } > iwram
	.bss (NOLOAD) : ALIGN(4) { __bss_start = .; *(.bss .bss.* COMMON) . = ALIGN(4); __bss_end = .; } > iwram
	/DISCARD/ : { *(.ARM.attributes) *(.comment) }
}
