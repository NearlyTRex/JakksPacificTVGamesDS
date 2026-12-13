#!/usr/bin/env python3
# license:GPL-2.0+
# copyright-holders:Team Europe
"""Sets the DSi ARM9i entry point (header 0x1C4) that ndstool leaves at 0.
usage: patch_dsi.py file.nds 0x02400800
The ARM7i entry is the ARM7 entry (0x034), which is the same address for both sections."""
import struct, sys
path, entry = sys.argv[1], int(sys.argv[2], 0)
d = bytearray(open(path, 'rb').read())
assert d[0x12] & 2, 'not a DSi-enhanced image'
d[0x1C4:0x1C8] = struct.pack('<I', entry)     # outside the header CRC range (0x000-0x15D)
open(path, 'wb').write(d)
print('ARM9i entry set to 0x%08X' % entry)
