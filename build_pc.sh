#!/bin/sh
# license:GPL-2.0+
# copyright-holders:Team Europe
# PC test builds (Linux, gcc). Not needed for the DS build.
#   spgpc   : reference emulator with the software renderer (writes PPM frames + WAV)
#   spgsim  : the same, plus a simulation of the DS video backend (s*.ppm frames)
#   spgjit  : runs the JIT's ARM output in Unicorn (needs libunicorn; LOCKSTEP=1 compares with the interpreter)
cd "$(dirname "$0")"
gcc -O2 -g -o spgpc pc/main.c pc/stats.c pc/dbg.c core/unsp.c core/spg.c core/games.c core/spg_audio.c core/render_sw.c core/render_fast.c -lm
gcc -O2 -g -DDSSIM -DPC_FAKE_HW -Inds/arm9 -o spgsim pc/main.c pc/dssim.c pc/stats.c pc/dbg.c nds/arm9/video.c core/unsp.c core/spg.c core/games.c core/spg_audio.c core/render_sw.c core/render_fast.c -lm
if [ -n "$UNICORN" ]; then
  gcc -O2 -g -DUSE_JIT -DJIT_UC -o spgjit pc/main.c pc/jit_uc.c pc/stats.c pc/dbg.c core/unsp.c core/spg.c core/jit.c core/spg_audio.c core/render_sw.c core/render_fast.c core/games.c \
    -I"$UNICORN/include" "$UNICORN/build/libunicorn.a" -lpthread -lm
fi
