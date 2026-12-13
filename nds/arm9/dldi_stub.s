@ license:GPL-2.0+
@ copyright-holders:Team Europe
@ DLDI driver stub (the flashcart loader patches its SD driver in here)
	.syntax unified
	.arm
	.section .dldi, "ax"
	.align	4
	.global	_io_dldi_stub
_io_dldi_stub:
	.word	0xBF8DA5ED		@ magic
	.asciz	" Chishm"		@ magic string
	.byte	0x01			@ version
	.byte	0x0F			@ log2 driver size (32KB)
	.byte	0x00			@ sections to fix
	.byte	0x0F			@ log2 allocated space (32KB)
	.ascii	"Default (No interface)"
	.space	48 - 22, 0
	.word	_io_dldi_stub		@ data start
	.word	_dldi_end		@ data end
	.word	0, 0			@ glue
	.word	0, 0			@ GOT
	.word	0, 0			@ bss
	.ascii	"DLDI"			@ io type
	.word	0			@ features
	.word	_dldi_false		@ startup
	.word	_dldi_false		@ isInserted
	.word	_dldi_false		@ readSectors
	.word	_dldi_false		@ writeSectors
	.word	_dldi_false		@ clearStatus
	.word	_dldi_false		@ shutdown
_dldi_false:
	mov	r0, #0
	bx	lr
	.space	32768 - (. - _io_dldi_stub)
_dldi_end:
