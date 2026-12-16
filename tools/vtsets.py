#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later
# Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE.
#
# vtsets.py MAME_NINTENDO_DIR > src/vt-sets.inc: MAME's V.R. Technology OneBus sets as NES 2.0
# images (mapper 256), each flash chip as the PRG and again as the CHR. Only set names and checksums.
import re, sys
d = sys.argv[1]
src = open(d + '/nes_vt02_vt03.cpp').read()
# Machine configs arqNES runs as plain OneBus: NTSC or PAL, no scrambled registers yet
plain = re.compile(r'^nes_vt_(pal_)?(512kb|1mb|2mb|4mb|8mb|16mb|32mb)$')
roms = {}
for m in re.finditer(r'ROM_START\(\s*(\w+)\s*\)(.*?)ROM_END', src, re.S):
    loads = re.findall(r'ROM_LOAD(\w*)\(\s*"[^"]*",\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+),\s*CRC\(([0-9a-fA-F]+)\)', m.group(2))
    roms[m.group(1)] = loads
sets = []
# Sets with their own controls, by MAME's driver class: the wireless sensors, pinball, mahjong panel
classes = { 'nes_vt_wldsoctv_state': 'ARCADE_SENSOR', 'nes_vt_ablpinb_state': 'ARCADE_PINBALL',
    'nes_vt_tvmjfc_state': 'ARCADE_MAHJONG' }
controls = []
for m in re.finditer(r'^CONS\(\s*[^,]+,\s*(\w+),\s*(\w+),\s*\w+,\s*(\w+),\s*\w+,\s*(\w+),', src, re.M):
    name, parent, machine, cls = m.groups()
    loads = roms.get(name, [])
    if not plain.match(machine) or len(loads) != 1 or loads[0][0] != '':
        continue
    _, at, size, crc = loads[0]
    size = int(size, 16)
    if int(at, 16) != 0 or size % 0x4000:
        continue
    pal = machine.startswith('nes_vt_pal')
    sets.append((name, None if parent == '0' else parent, int(crc, 16), size, pal))
    if cls in classes:
        controls.append((name, classes[cls]))
print('// Made by tools/vtsets.py from MAME\'s nes_vt02_vt03.cpp (David Haywood), BSD-3-Clause: its')
print('// V.R. Technology VT02/VT03 sets as NES 2.0 images (mapper 256), the flash as PRG and again as CHR.')
print()
print('static const struct ArcadePiece vtPieces[] = {')
for s in sets:
    for to in (0, s[3]):
        print('\t{ 0x%08X, 0x00000, 0x%06X, 0x%06X },' % (s[2], s[3], to))
print('};')
print()
print('static const struct ArcadeSet vtSets[] = {')
for i, (name, parent, crc, size, pal) in enumerate(sets):
    prg, chr_ = size // 0x4000, size // 0x2000
    h = [0x4E, 0x45, 0x53, 0x1A, prg & 0xFF, chr_ & 0xFF, 0x00, 0x08, 0x01, (prg >> 8) | (chr_ >> 8) << 4, 0x07, 0x00, 1 if pal else 0, 0x00, 0x00, 0x00]
    print('\t{ "%s", %s, { %s }, 0x%06X, %d, 2 },' % (name, '"%s"' % parent if parent else 'NULL', ', '.join('0x%02X' % b for b in h), 2 * size, 2 * i))
print('};')
print()
print('static const struct ArcadeControls vtControls[] = {')
for name, kind in controls:
    print('\t{ "%s", %s },' % (name, kind))
print('};')
