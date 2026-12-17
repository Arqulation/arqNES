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
src = open(d + '/nes_vt02_vt03.cpp').read() + open(d + '/nes_vt09.cpp').read()
# Each machine config's chip and settings, following the configs it calls: its SoC type, whether
# it's PAL, the $8000 and $4107 scrambles it sets and its address map
bodies = { m.group(1): m.group(2) for m in re.finditer(r'::(nes_vt\w*)\(machine_config &config\)\s*\{(.*?)\n\}', src, re.S) }
def machineText(name):
    body = bodies.get(name, '')
    return body + ''.join(machineText(c) for c in re.findall(r'^\s*(nes_vt\w*)\(config\);', body, re.M))
def variant(machine):
    """(submapper, PAL, opcode bits 5 and 6 swapped, NES 2.0 console type), or None for one arqNES
    can't run yet"""
    t = '\n'.join(l for l in machineText(machine).split('\n') if not l.strip().startswith('//'))
    if 'NES_VT09_SOC(' in t:
        return None if 'external_space_map_cart' in t else (0, False, False, 8)
    soc = re.search(r'NES_VT02_VT03_SOC(\w*)\(', t)
    if not soc or 'senwld' in t or 'majkon' in t:
        return None
    kind = soc.group(1)
    pal = kind.endswith('_PAL')
    kind = kind[:-4] if pal else kind
    alt = 'set_8000_scramble(0x3, 0x2, 0x1, 0x0, 0x5, 0x4)' in t
    swapped = 'set_8006_scramble(0x8, 0x7)' in t and 'set_410x_scramble(0x8, 0x7)' in t
    if 'set_8000_scramble' in t and not alt or 'set_8006_scramble' in t and not swapped:
        return None
    # NES 2.0 submappers: 1 Waixing VT03, 2 Power Joy, 3 Zechess/Hummer, 4 Sports, 5 Waixing VT02
    sub = { ('_WAIXING', True): 1, ('', False): 0, ('_HUMMER', False): 3, ('_SPORTS', False): 4,
        ('_WAIXING', False): 5, ('_SCRAMBLE', False): 0 }.get((kind, alt))
    if sub is None or swapped and sub:
        return None
    return (2 if swapped else sub, pal, kind == '_SCRAMBLE', 0)
roms = {}
for m in re.finditer(r'ROM_START\(\s*(\w+)\s*\)(.*?)ROM_END', src, re.S):
    loads = re.findall(r'ROM_LOAD(\w*)\(\s*"[^"]*",\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+),\s*CRC\(([0-9a-fA-F]+)\)', m.group(2))
    roms[m.group(1)] = loads
sets = []
# Sets with their own controls, by MAME's driver class: the wireless sensors, pinball, mahjong panel
classes = { 'nes_vt_wldsoctv_state': 'ARCADE_SENSOR', 'nes_vt_waixing_alt_sporzpp_state': 'ARCADE_SENSOR',
    'nes_vt_ablpinb_state': 'ARCADE_PINBALL', 'nes_vt_tvmjfc_state': 'ARCADE_MAHJONG' }
controls = []
# Sets whose ROM MAME rearranges as it loads (an init function) aren't taken
for m in re.finditer(r'^CONS\(\s*[^,]+,\s*(\w+),\s*(\w+),\s*\w+,\s*(\w+),\s*\w+,\s*(\w+),\s*(\w+),', src, re.M):
    name, parent, machine, cls, init = m.groups()
    if init != 'empty_init':
        continue
    loads = roms.get(name, [])
    v = variant(machine)
    if not v or len(loads) != 1 or loads[0][0] != '':
        continue
    _, at, size, crc = loads[0]
    size = int(size, 16)
    if int(at, 16) != 0 or size % 0x4000:
        continue
    sub, pal, swap, console = v
    sets.append((name, None if parent == '0' else parent, int(crc, 16), size, pal, sub, console))
    # Motion sensors on the extra inputs, which MAME feeds changing values
    kind = 'ARCADE_MOTION' if 'ablping_extraio_r' in machineText(machine) else classes.get(cls, 'ARCADE_BUILT_IN_PADS')
    if kind != 'ARCADE_BUILT_IN_PADS' or swap:
        controls.append((name, kind, swap))
print('// Made by tools/vtsets.py from MAME\'s nes_vt02_vt03.cpp and nes_vt09.cpp (David Haywood),')
print('// BSD-3-Clause: their V.R. Technology VT02, VT03 and VT09 sets as NES 2.0 images (mapper 256), the')
print('// flash as PRG and again as CHR.')
print()
print('static const struct ArcadePiece vtPieces[] = {')
for s in sets:
    for to in (0, s[3]):
        print('\t{ 0x%08X, 0x00000, 0x%06X, 0x%06X },' % (s[2], s[3], to))
print('};')
print()
print('static const struct ArcadeSet vtSets[] = {')
for i, (name, parent, crc, size, pal, sub, console) in enumerate(sets):
    prg, chr_ = size // 0x4000, size // 0x2000
    h = [0x4E, 0x45, 0x53, 0x1A, prg & 0xFF, chr_ & 0xFF, 0x00, 0x0B if console else 0x08, 0x01 | sub << 4,
        (prg >> 8) | (chr_ >> 8) << 4, 0x07, 0x00, 1 if pal else 0, console, 0x00, 0x00]
    print('\t{ "%s", %s, { %s }, 0x%06X, %d, 2 },' % (name, '"%s"' % parent if parent else 'NULL', ', '.join('0x%02X' % b for b in h), 2 * size, 2 * i))
print('};')
print()
print('static const struct ArcadeVariant vtVariants[] = {')
for name, kind, swap in controls:
    print('\t{ "%s", %s, %s },' % (name, kind, 'true' if swap else 'false'))
print('};')
