#!/usr/bin/env python3
# license:GPL-2.0+
# copyright-holders:Team Europe
"""Build the game archive and append it to the .nds file.

usage: mkarchive.py games.c romdir in.nds out.nds
Archive (at align(header[0x80], 512)):
  "SPGDSARC" u32 version u32 count, then count * { char id[16]; u32 off; u32 len; u32 rom_words; u32 crc }
  followed by the per-game page blobs (romcompress format), offsets relative to the archive start.
"""
import os, re, struct, subprocess, sys, zlib

games_c, romdir, nds_in, nds_out = sys.argv[1:5]
ids = re.findall(r'\{\s*"((?:jak|jsc|tvtch)\w+)"', open(games_c).read())
tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'romcompress')

entries = []
blobs = []
for gid in ids:
    d = os.path.join(romdir, gid)
    if not os.path.isdir(d):
        continue
    files = [f for f in os.listdir(d) if not f.startswith('.')]
    if not files:
        continue
    rom = os.path.join(d, files[0])
    tmp = '/tmp/claude-0/arc_%s.blob' % gid
    subprocess.run([tool, rom, tmp], check=True, stderr=subprocess.DEVNULL)
    b = open(tmp, 'rb').read()
    words = os.path.getsize(rom) // 2
    entries.append((gid, b, words))

nds = bytearray(open(nds_in, 'rb').read())
used = struct.unpack_from('<I', nds, 0x80)[0]
base = (max(used, len(nds)) + 511) & ~511
nds += b'\0' * (base - len(nds))
# header 0x80 = archive start (the emulator looks there first); header CRC covers 0x000-0x15D
struct.pack_into('<I', nds, 0x80, base)
crc = 0xFFFF
for b in nds[0:0x15E]:
    crc ^= b
    for _ in range(8):
        crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
struct.pack_into('<H', nds, 0x15E, crc)

hdr_len = 32 + 32 * len(entries)
save_off = (hdr_len + 511) & ~511          # 2KB EEPROM save slot per game, 0xFF = empty
off = save_off + 2048 * len(entries)
table = b''
data = b''
for gid, b, words in entries:
    table += struct.pack('<16sIIII', gid.encode(), off + len(data), len(b), words, zlib.crc32(b))
    data += b
    pad = (-len(data)) & 511
    data += b'\0' * pad
arc = b'SPGDSARC' + struct.pack('<IIIIII', 2, len(entries), save_off, 0, 0, 0) + table
arc += b'\0' * (save_off - len(arc))
arc += b'\xff' * (2048 * len(entries))
nds += arc + data
open(nds_out, 'wb').write(nds)
print('%d games, archive at 0x%x, total %.1f MB' % (len(entries), base, len(nds) / 1048576))
