#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE)
"""mkiso.py apploader.bin game.dol opening.bnr out.iso [rom.z64]"""
import struct, sys
app, dol, bnr, out = sys.argv[1:5]
rom = open(sys.argv[5], 'rb').read() if len(sys.argv) > 5 else b''
app, dol, bnr = (open(f, 'rb').read() for f in (app, dol, bnr))
al = lambda x, n: (x + n - 1) // n * n
fst_off = al(0x2440 + 32 + len(app), 0x800)
name = b'opening.bnr\0'
fst_size = 24 + len(name)
bnr_off = al(fst_off + fst_size, 0x800)
dol_off = al(bnr_off + len(bnr), 0x8000)
rom_off = al(dol_off + len(dol), 0x8000) if rom else 0
total = al((rom_off + len(rom)) if rom else (dol_off + len(dol)), 0x8000)
fst = struct.pack('>III', 0x01000000, 0, 2) + struct.pack('>III', 0, bnr_off, len(bnr)) + name
iso = bytearray(total)
def put(o, b): iso[o:o + len(b)] = b
put(0, b'G7GE01'); struct.pack_into('>I', iso, 0x1C, 0xC2339F3D)
put(0x20, b'GoldenEye 007')
struct.pack_into('>IIIIIII', iso, 0x420, dol_off, fst_off, fst_size, al(fst_size, 32), 0, dol_off, total - dol_off)
struct.pack_into('>II', iso, 0x418, 0x47454D30, rom_off)  # 'GEM0' + ROM image offset, read by gc/apploader.c
struct.pack_into('>IIIIIII', iso, 0x440, 0, 0x01800000, 0, 0, 0, 0, 1)  # bi2: 24 MB, region 1 = NTSC-U
put(0x2440, b'2026/12/25'.ljust(16, b'\0') + struct.pack('>IIII', 0x81200000, len(app), 0, 0) + app)
put(fst_off, fst); put(bnr_off, bnr); put(dol_off, dol)
if rom: put(rom_off, rom)
open(out, 'wb').write(iso)
print('%s: %.1f MB' % (out, total / 1e6))
