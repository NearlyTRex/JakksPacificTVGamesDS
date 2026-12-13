#!/usr/bin/env python3
# license:GPL-2.0+
# copyright-holders:Team Europe
"""profan.py JKDSPROF.BIN arm9.elf [n] : where the ARM9 time went on real hardware."""
import struct, subprocess, sys, bisect, collections
d = open(sys.argv[1], 'rb').read(); elf = sys.argv[2]; N = int(sys.argv[3]) if len(sys.argv) > 3 else 25
h = struct.unpack_from('<64I', d, 0)
assert d[:8] == b'JKDSPRF1', 'not a profile'
tot, other, frames = h[4], h[5], h[6]
jc, jsz, ht, hsz = h[7], h[8], h[9], h[10]
game = d[160:176].rstrip(b'\0').decode()
print('game %s  version %s  samples %d (%.1f s)  frames %d  dsi %d cpu133 %d sound %d skip %d zoom %d' % (
    game, d[8:16].rstrip(b'\0').decode(), tot, tot / 4000.0, frames, h[11], h[12], h[13], h[14], h[15]))
b = h[16:32]
print('bench: fps(last) %d emu %dus cpu %dus vid %dus arm7 %d%%  | jit code %dK cold %dK flushes %d rom faults %d' % (b[1], b[2], b[3], b[4], b[5], h[32] >> 10, h[33] >> 10, h[34], h[35]))
itcm = struct.unpack_from('<2048I', d, 4096)
main = struct.unpack_from("<16384I", d, 4096 + 8192)
jit = d[4096 + 8192 + 0x10000: 4096 + 8192 + 0x10000 + (2 << 20)]
htab = d[4096 + 8192 + 0x10000 + (2 << 20):]
syms = []
for l in subprocess.run(['llvm-nm', '-n', '--defined-only', elf], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 3 and p[1] in 'tTwW': syms.append((int(p[0], 16), p[2]))
addrs = [s[0] for s in syms]
def name(a):
    i = bisect.bisect_right(addrs, a) - 1
    return syms[i][1] if i >= 0 else hex(a)
per = collections.Counter()
for k, c in enumerate(itcm):
    if c: per[name(0x01FF8000 + k * 16)] += c
jitc = 0; jitb = collections.Counter()
for k, c in enumerate(main):
    if not c: continue
    a = 0x02000000 + k * 1024
    if jc <= a < jc + jsz: jitc += c; jitb[a] += c
    else: per[name(a)] += c
per['<JIT code>'] = jitc; per['<outside>'] = other
for n, c in per.most_common(N): print('%6.2f%%  %s' % (100.0 * c / tot, n))
# hot JIT regions -> guest blocks (htab entries: lpc+1, code entry; body via the prologue branch)
ents = []
for i in range(0, min(len(htab), hsz) // 8):
    k, code = struct.unpack_from('<II', htab, i * 8)
    if k and jc <= code < jc + jsz:
        o = code - jc + 20
        if o + 4 <= len(jit):
            w = struct.unpack_from('<I', jit, o)[0]
            if (w >> 24) & 0xf == 0xa:
                off = w & 0xffffff
                if off & 0x800000: off -= 0x1000000
                code = code + 20 + 8 + off * 4
        ents.append((code, k - 1))
ents.sort(); starts = [e[0] for e in ents]
print('\nhot JIT code (256 byte buckets -> nearest guest block):')
for a, c in jitb.most_common(12):
    i = bisect.bisect_right(starts, a + 1023) - 1
    g = '%06x' % ents[i][1] if i >= 0 else '?'
    print('  %08x %5.2f%%  guest %s' % (a, 100.0 * c / tot, g))
