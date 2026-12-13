# license:GPL-2.0+
# copyright-holders:Team Europe
# JAKKS TV Games DS - bare-metal Nintendo DS build with clang / ld.lld (no devkitPro libraries needed)
CC      = clang
LD      = ld.lld
OBJCOPY = llvm-objcopy
NDSTOOL ?= ndstool

CFLAGS_COMMON = -MMD -MP -Iinclude -O2 -g -ffreestanding -fno-builtin-printf -nostdlib -Wall -Wno-unused-function \
	-fomit-frame-pointer -ffunction-sections -fdata-sections -marm -mfloat-abi=soft
CFLAGS9 = --target=armv5te-none-eabi -mcpu=arm946e-s $(CFLAGS_COMMON) $(EXTRA9) -DARM9 -DSPG_PAGED_ROM -DSPG_PROF_DS -DUSE_JIT -DSPG_LINE_BATCH=4
CFLAGS7 = --target=armv4t-none-eabi -mcpu=arm7tdmi $(CFLAGS_COMMON) -Wno-atomic-alignment -Iarm7/twl -DARM7 -DARM7_PROF

ROMDIR ?= roms

B = build
SRC9 = ../core/jit.c arm9/main.c arm9/video.c arm9/ui.c arm9/uifont.c arm9/romcache.c arm9/storage.c arm9/music.c ../core/unsp.c ../core/spg.c ../core/games.c common/rt.c common/inflate.c
ASM9 = arm9/crt0.s arm9/cache.s arm9/jit_ds.s arm9/dldi_stub.s arm9/vidasm.s
SRC7 = arm7/main7.c arm7/sdmmc7.c arm7/twl/tmio_twl.c arm7/twl/sdmmc_twl.c ../core/spg_audio.c common/rt.c
ASM7 = arm7/ntr_entry.s arm7/crt7.s arm7/mix7.s

OBJ9 = $(patsubst %,$(B)/9/%.o,$(notdir $(SRC9) $(ASM9)))
OBJ7 = $(patsubst %,$(B)/7/%.o,$(notdir $(SRC7) $(ASM7)))
vpath %.c arm9 arm7 arm7/twl common ../core
vpath %.s arm9 arm7

all: jakkstvds.nds

# the emulator (ROMs are loaded from a folder on the SD card)
jakkstvds.nds: spgds.nds
	cp $< $@

tools/romcompress: tools/romcompress.c common/inflate.c
	gcc -O2 -o $@ $^ -lz

arm9/font.c: tools/mkfont.py
	python3 tools/mkfont.py $@

$(B)/9/%.c.o: %.c
	@mkdir -p $(B)/9
	$(CC) $(CFLAGS9) -c $< -o $@
$(B)/9/%.s.o: %.s
	@mkdir -p $(B)/9
	$(CC) --target=armv5te-none-eabi -mcpu=arm946e-s -c $< -o $@
$(B)/7/%.c.o: %.c
	@mkdir -p $(B)/7
	$(CC) $(CFLAGS7) -c $< -o $@
$(B)/7/%.s.o: %.s
	@mkdir -p $(B)/7
	$(CC) --target=armv4t-none-eabi -mcpu=arm7tdmi -c $< -o $@

$(B)/arm9.elf: $(OBJ9) arm9/ds9.ld
	$(LD) -T arm9/ds9.ld --gc-sections -o $@ $(OBJ9)
$(B)/arm7.elf: $(OBJ7) arm7/ds7.ld
	$(LD) -T arm7/ds7.ld --gc-sections -o $@ $(OBJ7)
$(B)/%.bin: $(B)/%.elf
	$(OBJCOPY) -O binary $< $@

# DSi-enhanced image (TWL mode on a DSi / 3DS, DS mode on a DS and as fallback):
#   ARM9i = the same ARM9 code linked at 0x02400000 (16 MB RAM window), entry 0x02400800 (header 0x1C4, patched below)
#   ARM7i = the same ARM7 code at 0x03800000 (shares the ARM7 entry 0x034 with the DS ARM7)
# ndstool takes the TWL segments (flag 0x100000) of the two ELF files as the DSi binaries.
$(B)/ds9i.ld: arm9/ds9.ld Makefile
	@mkdir -p $(B)
	sed -e 's/ewram : ORIGIN = 0x02000000, LENGTH = 0x3F0000/ewram : ORIGIN = 0x02400000, LENGTH = 0x00A70000/' \
	    -e 's/__heap_limit = 0x023E0000;/__heap_limit = 0x02E70000;/' $< > $@
$(B)/arm9i.elf: $(OBJ9) $(B)/ds9i.ld
	$(LD) -T $(B)/ds9i.ld --gc-sections -o $@ $(OBJ9)
$(B)/arm9i.bin: $(B)/arm9i.elf
	$(OBJCOPY) -O binary $< $@
$(B)/ds7i.ld: arm7/ds7.ld Makefile
	@mkdir -p $(B)
	sed -e 's/iwram : ORIGIN = 0x03800000, LENGTH = 0xF000/iwram : ORIGIN = 0x02E80000, LENGTH = 0x10000/' \
	    -e 's/ENTRY(_start)/ENTRY(_start_common)/' $< > $@
$(B)/arm7i.elf: $(filter-out $(B)/7/ntr_entry.s.o,$(OBJ7)) $(B)/ds7i.ld
	$(LD) -T $(B)/ds7i.ld --gc-sections -o $@ $(filter-out $(B)/7/ntr_entry.s.o,$(OBJ7))
$(B)/arm7i.bin: $(B)/arm7i.elf
	$(OBJCOPY) -O binary $< $@
$(B)/%.bin.o: $(B)/%.bin
	cd $(B) && $(OBJCOPY) -I binary -O elf32-littlearm $(notdir $<) $(notdir $@)
$(B)/arm9p.elf: $(B)/arm9.bin.o $(B)/arm9i.bin.o tools/pack9.ld
	$(LD) -T tools/pack9.ld -o $@ $(B)/arm9.bin.o $(B)/arm9i.bin.o
$(B)/arm7p.elf: $(B)/arm7.bin.o $(B)/arm7i.bin.o tools/pack7.ld
	$(LD) -T tools/pack7.ld -o $@ $(B)/arm7.bin.o $(B)/arm7i.bin.o

spgds.nds: $(B)/arm9p.elf $(B)/arm7p.elf
	$(NDSTOOL) -c $@ -9 $(B)/arm9p.elf -7 $(B)/arm7p.elf -h 0x4000 -uc 2 \
		-b tools/icon.png "JAKKS TV Games DS;SPG2xx TV game emulator;v1.22 - ROMs in a folder on the card" -g "####" 00 "JAKKSTVGAME" 2>&1 | tail -1
	python3 tools/patch_dsi.py $@ 0x02400800

arm9/uifont.c: tools/mkfont.py
	python3 tools/mkfont.py $@

# optional: emulator + all games from $(ROMDIR) appended as an archive (legacy single-file build)
jakksds.nds: spgds.nds tools/romcompress tools/mkarchive.py ../core/games.c
	python3 tools/mkarchive.py ../core/games.c $(ROMDIR) spgds.nds $@

-include $(wildcard $(B)/9/*.d $(B)/7/*.d)

.PHONY: all clean
clean:
	rm -rf $(B) spgds.nds jakkstvds.nds jakksds.nds
