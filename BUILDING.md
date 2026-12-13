# Building JAKKS TV Games DS

The emulator is a bare-metal Nintendo DS program. It does **not** use libnds or devkitARM;
it is built with the LLVM toolchain and `ndstool`.

## Requirements

- `clang`, `ld.lld` and `llvm-objcopy` (LLVM 14 or newer, with the ARM target)
- `ndstool` from BlocksDS (https://github.com/blocksds/ndstool). It must be able to build
  DSi-enhanced images from ELF files (`-uc 2`); the BlocksDS version does.
- GNU `make`
- Optional: `python3` (regenerating the UI font), `gcc` (PC test builds)

## Nintendo DS build

```sh
cd nds
make                                  # -> nds/jakkstvds.nds
make NDSTOOL=/path/to/ndstool         # if ndstool is not in your PATH
```

The result is `nds/jakkstvds.nds`. `make clean` removes all build output.

## PC test builds (optional)

`build_pc.sh` builds command-line tools for Linux that run the same emulation core on a PC:

| Tool | Purpose |
|---|---|
| `spgpc` | Reference emulator with a software renderer; writes PPM frames and a WAV file |
| `spgsim` | As `spgpc`, plus a simulation of the DS video backend (`s*.ppm` frames) |
| `spgjit` | Runs the recompiler's ARM output in the Unicorn engine; with `LOCKSTEP=1` every block is checked against the interpreter |

```sh
./build_pc.sh                                     # spgpc, spgsim
UNICORN=/path/to/unicorn ./build_pc.sh            # also spgjit (needs a built Unicorn)
./spgpc rom.bin 600 out 60 inputs.txt             # rom, frames, output dir, dump interval, input script
```

Input script lines are `first_frame last_frame mask` (hexadecimal). With `DSKEYS=1` the mask is
given in DS buttons: A=1, B=2, Select=4, Start=8, Right=10, Left=20, Up=40, Down=80, R=100, L=200, X=400, Y=800.

## Source layout

| Path | Contents |
|---|---|
| `core/unsp.c` | µ'nSP CPU interpreter |
| `core/jit.c` | µ'nSP to ARM dynamic recompiler |
| `core/spg.c` | SPG2xx system: memory map, timers, DMA, I/O, interrupts |
| `core/spg_audio.c` | SPG2xx sound (runs on the ARM7) |
| `core/games.c` | Game database: memory maps, save types, input mappings |
| `core/render_sw.c` | Software renderer (PC reference only) |
| `core/render_fast.c` | Faster software renderer, same output (3DS; `RFCHECK=1` in `pc/main.c` compares) |
| `nds/arm9/` | ARM9 side: main loop and menus, DS video backend, ROM page cache, FAT/DLDI storage, UI |
| `nds/arm7/` | ARM7 side: sound mixer |
| `nds/common/` | Shared code: IPC block, registers, runtime, inflate |
| `nds/arm9/romdb.h` | Sizes and checksums of the supported ROM images |
| `pc/` | PC test harness |
| `tools/profan.py` | Analyses a `JKDSPROF.BIN` profile recorded on the hardware |

## Notes

- The image is DSi-enhanced. It carries DSi sections (ARM9i at 0x02400000, ARM7i at 0x02E80000) so that launchers
  start it in DSi mode, but both CPUs always run their normal code from the first 4 MB / ARM7 WRAM, like libnds
  programs. In DSi mode the games use the RAM from 0x02440000 to 0x02E70000.
- The first four ARM9 instructions match the libnds start-up. Loaders such as nds-bootstrap then treat the
  program like a libnds program: in DSi mode it uses the console's SD card itself. That is done with the
  BlocksDS libnds SD driver in `nds/arm7/twl/` (unchanged apart from one removed include) (based on dsi_sdmmc by profi200, Zlib license);
  `nds/arm7/sdmmc7.c` only connects it to our ARM7.
- Exit follows libnds `exit()`: the launcher's bootstub (0x02FF4000) if present, including the ARM7 reset handshake
  through the IPC FIFO; otherwise reboot (DSi) and power off. The ARM9/ARM7 shared block sits at 0x023E0000, below
  the area a launcher's bootstub occupies on a DS.
- The credits music (`nds/arm9/music.c`) is synthesised at run time and played on sound channel 2.
- The first 2 KB of the ARM9 binary are padding (the cartridge secure area); the entry point is 0x02000800.

- Guest RAM lives in ITCM so that guest word `a` is at address `2*a`; the recompiler relies on this.
- The ARM7 sleeps between mixing steps. A busy-waiting ARM7 steals the main memory bus from the
  ARM9 and slows the whole emulation down considerably.
