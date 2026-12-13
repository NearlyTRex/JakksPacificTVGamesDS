#!/usr/bin/env python3
# license:GPL-2.0+
# copyright-holders:Team Europe
"""Draws the 32x32 DS menu icon (tools/icon.png): a red badge with a bold JAKKS-style lettering on a dark,
modern blue/violet gradient, a TV antenna on top and a gold "TV" below. At most 15 opaque colours plus
transparent corners (ndstool makes the transparent colour palette entry 0)."""
import sys
from PIL import Image

W = 32
C = {
    'bg0': (12, 16, 40), 'bg1': (20, 24, 62), 'bg2': (34, 30, 88), 'bg3': (54, 36, 116),
    'redd': (150, 16, 22), 'red': (226, 36, 30), 'redl': (255, 98, 72),
    'white': (255, 255, 255), 'shadow': (92, 10, 16),
    'gold': (255, 196, 46), 'goldd': (196, 120, 18),
    'ant': (150, 166, 214), 'tip': (70, 210, 255), 'rim': (96, 82, 170),
}

# bold 4x7 letters
FONT = {
    'J': ["1111", "0011", "0011", "0011", "0011", "1011", "1110"],
    'A': ["0110", "1111", "1001", "1001", "1111", "1001", "1001"],
    'K': ["1001", "1011", "1110", "1100", "1110", "1011", "1001"],
    'S': ["0111", "1100", "1100", "0110", "0011", "0011", "1110"],
}
TV = {'T': ["111", "010", "010", "010", "010"], 'V': ["101", "101", "101", "101", "010"]}

img = [[None] * W for _ in range(W)]

def put(x, y, c):
    if 0 <= x < W and 0 <= y < W:
        img[y][x] = c

# background: diagonal gradient in 4 bands with a little ordered dither between them
bayer = [[0, 2], [3, 1]]
for y in range(W):
    for x in range(W):
        t = (x + y) / (2 * (W - 1)) * 3.0          # 0..3
        band = int(t)
        frac = t - band
        if band < 3 and frac > 0.75 and (frac - 0.75) * 16 > bayer[y & 1][x & 1] + 0.5:
            band += 1                                   # dither only a narrow seam between bands
        img[y][x] = ['bg0', 'bg1', 'bg2', 'bg3'][min(band, 3)]

# rim (1 px, subtle) and rounded corners (transparent)
for i in range(W):
    for (x, y) in ((i, 0), (i, W - 1), (0, i), (W - 1, i)):
        put(x, y, 'rim')
for (x, y) in ((0, 0), (1, 0), (0, 1), (W - 1, 0), (W - 2, 0), (W - 1, 1),
               (0, W - 1), (1, W - 1), (0, W - 2), (W - 1, W - 1), (W - 2, W - 1), (W - 1, W - 2)):
    img[y][x] = None
for (x, y) in ((1, 1), (W - 2, 1), (1, W - 2), (W - 2, W - 2)):
    img[y][x] = 'rim'

# antenna
for i in range(6):
    put(15 - i, 8 - i, 'ant')
    put(16 + i, 8 - i, 'ant')
put(9, 2, 'tip'); put(22, 2, 'tip'); put(9, 3, 'tip'); put(22, 3, 'tip')
put(15, 8, 'ant'); put(16, 8, 'ant')

# red badge with rounded ends, a light top edge and a dark bottom edge
X0, X1, Y0, Y1 = 2, 29, 9, 20
for y in range(Y0, Y1 + 1):
    for x in range(X0, X1 + 1):
        corner = (x in (X0, X1)) and (y in (Y0, Y1))
        if corner:
            continue
        c = 'red'
        if y == Y0 or (y == Y0 + 1 and x in (X0, X1)):
            c = 'redl'
        if y == Y1 or y == Y1 - 1 and x in (X0, X1):
            c = 'redd'
        put(x, y, c)

# JAKKS lettering with a drop shadow
word = "JAKKS"
x = 4
ly = 11
for ch in word:
    g = FONT[ch]
    for r, row in enumerate(g):
        for c, b in enumerate(row):
            if b == '1':
                sx, sy = x + c + 1, ly + r + 1
                if img[sy][sx] in ('red', 'redd', 'redl'):
                    put(sx, sy, 'shadow')
    for r, row in enumerate(g):
        for c, b in enumerate(row):
            if b == '1':
                put(x + c, ly + r, 'white')
    x += 5

# gold "TV" below, with a darker underline
x = 12
for ch in "TV":
    for r, row in enumerate(TV[ch]):
        for c, b in enumerate(row):
            if b == '1':
                put(x + c, 23 + r, 'gold')
    x += 4
for xx in range(9, 23):
    put(xx, 29, 'goldd')

out = Image.new('RGBA', (W, W))
for y in range(W):
    for x in range(W):
        c = img[y][x]
        out.putpixel((x, y), (0, 0, 0, 0) if c is None else C[c] + (255,))
cols = {img[y][x] for y in range(W) for x in range(W) if img[y][x]}
assert len(cols) <= 15, cols
out.save(sys.argv[1] if len(sys.argv) > 1 else 'icon.png')
print(len(cols), 'colours')
