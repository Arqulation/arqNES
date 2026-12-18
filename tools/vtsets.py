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
src = ''.join(open(d + '/' + f).read() for f in ('nes_vt02_vt03.cpp', 'nes_vt09.cpp', 'nes_vt369_vtunknown.cpp',
    'nes_vt32.cpp', 'nes_vt42xx.cpp'))
# Each machine config's chip and settings, following the configs it calls: its SoC type, whether
# it's PAL, the $8000 and $4107 scrambles it sets and its address map
bodies = { m.group(1): m.group(2) for m in re.finditer(r'::(\w+)\(machine_config &config\)\s*\{(.*?)\n\}', src, re.S) }
def machineText(name):
    body = bodies.get(name, '')
    return body + ''.join(machineText(c) for c in re.findall(r'^\s*(\w+)\(config\);', body, re.M))
def variant(machine):
    """(submapper, PAL, OPCODE_SWAP_* kind, NES 2.0 console type, $412C lines), or None for one arqNES
    can't run yet"""
    t = '\n'.join(l for l in machineText(machine).split('\n') if not l.strip().startswith('//'))
    if 'NES_VT09_SOC(' in t:
        return None if 'external_space_map_cart' in t else (0, False, 'OPCODE_SWAP_NONE', 8, 0)
    # VT32 and VT42xx chips, with what their $412C lines reach (board/onebus.c lines())
    lines = next((n for k, n in (('fcpocket_412c_w', 2), ('bittboy_412c_w', 3), ('gprnrs16_412c_w', 4),
        ('fapocket_412c_w', 5)) if k in t), 1)
    for soc, console in (('NES_VT32_SOC', 9), ('NES_VT42XX_SOC', 8)):
        if soc + '(' in t or soc + '_PAL(' in t:
            return (0, soc + '_PAL(' in t, 'OPCODE_SWAP_NONE', console, lines)
    # VT369 chips on one plain flash chip, with the opcode swap their chip switches on at reset, and
    # the port that drives the flash's A25 past 32 MB (board/onebus.c vt369Bank()): 1 $4152, 2 $411E
    vt369 = re.fullmatch(r'vt36x(_swap|_altswap)?_(512kb|1mb|2mb|4mb|8mb|16mb|32mb)(_2banks_lexi(300)?)?', machine)
    if vt369:
        swap = { 'VT369_SOC_INTROM_NOSWAP(': 'OPCODE_SWAP_NONE', 'VT369_SOC_INTROM_SWAP(': 'OPCODE_SWAP_5_6',
            'VT369_SOC_INTROM_ALTSWAP(': 'OPCODE_SWAP_1_4' }
        bank = 0 if not vt369.group(3) else 2 if vt369.group(4) else 1
        return next((0, False, s, 10, bank) for k, s in swap.items() if k in t)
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
    return (2 if swapped else sub, pal, 'OPCODE_SWAP_5_6' if kind == '_SCRAMBLE' else 'OPCODE_SWAP_NONE', 0, 0)
# A VT369's internal ROM, by the macro its sets name it with
internal = { m.group(1): int(m.group(2), 16) for m in re.finditer(r'#define (VT3XX_INTERNAL_\w+)[^#]*?CRC\(([0-9a-fA-F]+)\)', src) }
roms, internals = {}, {}
for m in re.finditer(r'ROM_START\(\s*(\w+)\s*\)(.*?)ROM_END', src, re.S):
    loads = re.findall(r'ROM_LOAD(\w*)\(\s*"[^"]*",\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+),\s*CRC\(([0-9a-fA-F]+)\)', m.group(2))
    roms[m.group(1)] = loads
    macro = re.search(r'^\s*(VT3XX_INTERNAL_\w+)', m.group(2), re.M)
    internals[m.group(1)] = internal[macro.group(1)] if macro else None
sets = []
# Sets with their own controls, by MAME's driver class: the wireless sensors, pinball, mahjong panel
classes = { 'nes_vt_wldsoctv_state': 'ARCADE_SENSOR', 'nes_vt_waixing_alt_sporzpp_state': 'ARCADE_SENSOR',
    'nes_vt_ablpinb_state': 'ARCADE_PINBALL', 'nes_vt_tvmjfc_state': 'ARCADE_MAHJONG' }
controls = []
# Sets whose ROM MAME rearranges as it loads (an init function, a byte-swapped load) aren't taken, but
# for the boards that wire the flash's address or data lines in another order (ArcadeVariant.flashWiring)
wirings = { ('empty_init', ''): 0, ('init_lxcmcypp', ''): 1, ('init_g9_666', ''): 2, ('init_rfcp168', ''): 3,
    ('init_hhgc319', ''): 4, ('init_bl339', ''): 5, ('init_gamezn2', '16_WORD_SWAP'): 6, ('init_protpp', ''): 7,
    ('init_hs36in1', ''): 8 }
for m in re.finditer(r'^CONS\(\s*[^,]+,\s*(\w+),\s*(\w+),\s*\w+,\s*(\w+),\s*\w+,\s*(\w+),\s*(\w+),', src, re.M):
    name, parent, machine, cls, init = m.groups()
    loads = roms.get(name, [])
    v = variant(machine)
    if not v or len(loads) != 1 or (init, loads[0][0]) not in wirings:
        continue
    wiring = wirings[(init, loads[0][0])]
    _, at, size, crc = loads[0]
    size = int(size, 16)
    if int(at, 16) != 0 or size % 0x4000:
        continue
    sub, pal, swap, console, lines = v
    # One A25 line reaches 64 MB of a bigger chip
    if console == 10 and lines:
        size = min(size, 0x4000000)
    if console == 10 and cls != 'vt36x_state':
        continue
    sets.append((name, None if parent == '0' else parent, int(crc, 16), size, pal, sub, console, lines, internals.get(name)))
    # Motion sensors on the extra inputs, which MAME feeds changing values
    kind = 'ARCADE_MOTION' if 'ablping_extraio_r' in machineText(machine) else classes.get(cls, 'ARCADE_BUILT_IN_PADS')
    if kind != 'ARCADE_BUILT_IN_PADS' or swap != 'OPCODE_SWAP_NONE' or wiring:
        controls.append((name, kind, swap, wiring))
print('// Made by tools/vtsets.py from MAME\'s nes_vt02_vt03.cpp, nes_vt09.cpp, nes_vt369_vtunknown.cpp, nes_vt32.cpp')
print('// and nes_vt42xx.cpp (David Haywood), BSD-3-Clause: their V.R. Technology VT02, VT03, VT09, VT369, VT32')
print('// and VT42xx sets as NES 2.0 images (mapper 256), the flash as PRG and again as CHR, a VT369\'s')
print('// internal ROM as misc ROM.')
print()
print('static const struct ArcadePiece vtPieces[] = {')
for s in sets:
    for to in (0, s[3]):
        print('\t{ 0x%08X, 0x00000, 0x%06X, 0x%06X },' % (s[2], s[3], to))
    if s[8] is not None:
        print('\t{ 0x%08X, 0x00000, 0x001000, 0x%06X },' % (s[8], 2 * s[3]))
print('};')
print()
print('static const struct ArcadeSet vtSets[] = {')
first = 0
def romSize(size, unit):
    """A NES 2.0 ROM size's low byte and high nibble: in units, or past 0xEFF units (32 MB of CHR) as a
    power of two in the exponent form"""
    n = size // unit
    if n <= 0xEFF:
        return n & 0xFF, n >> 8
    assert size & (size - 1) == 0
    return (size.bit_length() - 1) << 2, 0xF
for name, parent, crc, size, pal, sub, console, lines, introm in sets:
    (prg, prgHigh), (chr_, chrHigh) = romSize(size, 0x4000), romSize(size, 0x2000)
    # A VT32's 32 KB of work RAM (8 KB of CPU RAM and the extended palette among it) and 8 KB of CHR RAM
    vt32 = console == 9
    h = [0x4E, 0x45, 0x53, 0x1A, prg, chr_, 0x00, 0x0B if console else 0x08, 0x01 | sub << 4,
        prgHigh | chrHigh << 4, 0x09 if vt32 else 0x07, 0x07 if vt32 else 0x00, 1 if pal else 0, console | lines << 4,
        0 if introm is None else 1, 0x00]
    count = 2 if introm is None else 3
    print('\t{ "%s", %s, { %s }, 0x%06X, %d, %d },' % (name, '"%s"' % parent if parent else 'NULL', ', '.join('0x%02X' % b for b in h),
        2 * size + (0 if introm is None else 0x1000), first, count))
    first += count
print('};')
print()
print('static const struct ArcadeVariant vtVariants[] = {')
for name, kind, swap, wiring in controls:
    print('\t{ "%s", %s, %s, %d },' % (name, kind, swap, wiring))
print('};')
