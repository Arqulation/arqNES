#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later
# Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE.
#
# arcadesets.py <MAME's src/mame/nintendo> > src/arcade-sets.inc
# MAME's VS. System and PlayChoice-10 sets, and its multigame cabinets and store displays, each as the pieces of its chips (CRC, offset, length) that
# make an NES 2.0 image after its header, for src/arcade.c. Everything comes from MAME's drivers
# (BSD-3-Clause; made from MAME commit 774a180df2, August 2026), read as below, and from the facts in
# SEEN that running the sets showed:
# - the chips: each set's ROM regions ("prg" and "gfx1"; a DualSystem's "sub" and "gfx2" follow);
# - a VS. board's mapper: its init function's banking (vsnormal 99, vskonami VRC1 75, drmario MMC1 1,
#   vsvram UNROM 2, vs108 and its protected kin Namco 108 206, platoon Sunsoft-3 67); its 2 KB of RAM
#   at $6000, which MAME keeps (NVRAM); its 4 KB of name tables (four screens); vsvram's 8 KB of CHR
#   RAM;
# - a VS. board's PPU: the machine's RC2C05 (jajamaru, mightybj, vsgshoe, topgun: -01 to -04), else the
#   palette its ROMs load: an RP2C04's (0001 to 0004), or the standard one, an RP2C03;
# - a VS. board's protection or second board: init rbibb 1, tkoboxng 2, supxevs 3, bnglngby 6 (its
#   "user1" ROM runs on a second board), vsdual 5, and the protected inputs of iceclmbj 4;
# - which controller a player's one pad drives: $4016, whose bit 2 is the cabinet's one-player start in
#   all of MAME's VS. inputs, so that a pad's start button begins a game; or a VS. Zapper where MAME's
#   inputs have one;
# - a PlayChoice-10 cartridge's board: its init function's name.
# - a cabinet's or display's board (src/boards/cabinet.c): its machine or, for the displays, its set, in
#   CABINETS, with where that board's ROMs go in the image.
# The sets are MAME's VS. UniSystem and DualSystem machines and the PlayChoice-10 boards in BOARDS.
import re
import sys
from array import array

# Facts MAME's drivers don't give, seen running the sets in arqNES: sets whose first player's stick is
# read from $4017 only, so that a pad there (0x05: arqNES swaps the pads) starts and plays them and one
# on $4016 only starts them
SEEN = {'rbibb': 0x05, 'rbibba': 0x05}
# A set MAME has as a UniSystem whose program is a DualSystem's, the same on both boards (its chips are
# labelled for either): each tells by $4016's bit 7 which it's on, and waits at the start for the other's
# word in the RAM they share
BOTH_BOARDS = {'hogalleyi'}

# MAME's PlayChoice-10 boards: mapper, mirroring ('h', 'v', '4', '1' for one screen), KB of CHR RAM and
# of PRG RAM
BOARDS = {'playch10': (0, 'v', 0, 0), 'pc_gun': (0, 'v', 0, 0), 'pc_hrz': (0, 'h', 0, 0), 'pcaboard': (3, 'v', 0, 0),
          'pcbboard': (2, 'v', 8, 0), 'pccboard': (3, 'v', 0, 0), 'pcdboard': (1, 'v', 8, 8), 'pceboard': (9, 'v', 0, 0),
          'pcfboard': (1, 'v', 0, 8), 'pcgboard': (4, 'v', 0, 8), 'pcgboard_type2': (4, '4', 0, 8),
          'pchboard': (119, 'v', 8, 8), 'pciboard': (7, '1', 8, 0), 'pckboard': (1, 'v', 8, 8)}

VS_MACHINES = {'vsnes': None, 'jajamaru': 8, 'mightybj': 9, 'vsgshoe': 10, 'topgun': 11, 'vsdual': None}
VS_MAPPERS = {'vsnormal': 99, 'vsgun': 99, 'vsgshoe': 99, 'bnglngby': 99, 'vsdual': 99, 'vskonami': 75, 'drmario': 1,
              'vsvram': 2, 'vs108': 206, 'rbibb': 206, 'supxevs': 206, 'tkoboxng': 206, 'vsfdf': 206, 'platoon': 67}
VS_HARDWARE = {'rbibb': 1, 'tkoboxng': 2, 'supxevs': 3, 'vsdual': 5, 'bnglngby': 6}
NUMBER = r'(0x[0-9a-fA-F]+|\d+)'


def parse(path):
    return parse_text(open(path).read())


def parse_text(src):
    games = {}
    for m in re.finditer(r'^GAME\(\s*\d+,\s*(\w+),\s*(\w+),\s*(\w+),\s*(\w+),\s*\w+,\s*(\w+),', src, re.M):
        name, parent, machine, inputs, init = m.groups()
        games[name] = {'parent': parent, 'machine': machine, 'inputs': inputs, 'init': init.replace('init_', '')}
    sets = {}
    for m in re.finditer(r'ROM_START\(\s*(\w+)\s*\)(.*?)ROM_END', src, re.S):
        regions = {}
        current = None
        palette = None
        for line in m.group(2).splitlines():
            p = re.search(r'PALETTE_(STANDARD|2C04_000(\d))\(\s*"ppu1', line)
            if p:
                palette = int(p.group(2)) + 1 if p.group(2) else 0
            r = re.search(r'ROM_REGION\(\s*' + NUMBER + r',\s*"([^"]+)"', line)
            if r:
                current = r.group(2)
                regions[current] = [int(r.group(1), 0), []]
                continue
            r = re.search(r'ROM_LOAD\(\s*"[^"]+",\s*' + NUMBER + r',\s*' + NUMBER + r',\s*(?:BAD_DUMP\s*)?CRC\(([0-9a-fA-F]+)\)', line)
            if r and current:
                regions[current][1].append(('load', int(r.group(1), 0), int(r.group(3), 16), int(r.group(2), 0)))
                continue
            r = re.search(r'ROM_RELOAD\(\s*' + NUMBER + r',\s*' + NUMBER, line)
            if r and current:
                regions[current][1].append(('reload', int(r.group(1), 0), int(r.group(2), 0)))
                continue
            r = re.search(r'ROM_CONTINUE\(\s*' + NUMBER + r',\s*' + NUMBER, line)
            if r and current:
                regions[current][1].append(('continue', int(r.group(1), 0), int(r.group(2), 0)))
        sets[m.group(1)] = (regions, palette)
    # Each input definition's own base
    includes = {}
    for m in re.finditer(r'INPUT_PORTS_START\(\s*(\w+)\s*\)(.*?)INPUT_PORTS_END', src, re.S):
        i = re.search(r'PORT_INCLUDE\(\s*(\w+)\s*\)', m.group(2))
        includes[m.group(1)] = i.group(1) if i else None
    return games, sets, includes


def chain(includes, name):
    # An input definition and the ones it builds on
    out = []
    while name:
        out.append(name)
        name = includes.get(name)
    return out


# Where a byte comes from, as one number: the chip's CRC in the high half and the offset in it in the low
# half (one number a byte, as the largest sets are megabytes), or NOWHERE
NOWHERE = 2 ** 64 - 1


def run(crc, at, n):
    return array('Q', range(crc << 32 | at, (crc << 32 | at) + n))


def region(spec):
    # Where each byte of a region comes from
    size, ops = spec
    origin = array('Q', [NOWHERE]) * size
    crc, length, used = None, 0, 0
    for op in ops:
        if op[0] == 'load':
            _, at, crc, length = op
            used = length
            origin[at:at + length] = run(crc, 0, length)
        elif op[0] == 'reload':
            _, at, n = op
            origin[at:at + n] = run(crc, 0, n)
        else:
            _, at, n = op
            origin[at:at + n] = run(crc, used, n)
            used += n
    return origin


def shift(size):
    # NES 2.0's RAM sizes: 64 << n bytes
    n = 0
    while size and (64 << n) < size:
        n += 1
    return n


def header(mapper, prg, chr_, console, mirroring='4', prg_ram=0, prg_nvram=0, chr_ram=0, ppu=0, hardware=0,
           device=0):
    h = bytearray(16)
    h[0:4] = b'NES\x1a'
    h[4] = len(prg) // 16384 & 0xFF
    h[5] = len(chr_) // 8192 & 0xFF
    h[6] = (mapper & 15) << 4 | {'4': 8, 'v': 1}.get(mirroring, 0) | (2 if prg_nvram else 0)
    h[7] = (mapper & 0xF0) | 0x08 | console
    h[8] = mapper >> 8
    h[9] = (len(prg) // 16384) >> 8 | ((len(chr_) // 8192) >> 8) << 4
    h[10] = shift(prg_ram) | shift(prg_nvram) << 4
    h[11] = shift(chr_ram)
    h[13] = ppu | hardware << 4
    h[15] = device
    return bytes(h)


def vs_sets(path):
    games, sets, includes = parse(path)
    out = []
    for name, (regions, palette) in sets.items():
        game = games.get(name)
        if not game or game['machine'] not in VS_MACHINES or 'prg' not in regions:
            continue
        init = game['init']
        prg = region(regions['prg'])
        chr_ = region(regions['gfx1']) if 'gfx1' in regions else array('Q')
        if 'sub' in regions:
            # A DualSystem: the second board's 32 KB and CHR after the first's
            prg += region(regions['sub'])[-0x8000:]
            chr_ += region(regions['gfx2'])
        if name in BOTH_BOARDS:
            prg += prg
            chr_ += chr_
        if init == 'bnglngby':
            # The protection's 8 KB, mirrored to 16 KB, for a second board to run
            user = region(regions['user1'])
            prg += user + user
        if len(prg) == 0xA000:
            # The bankable 16 KB chip's halves are $8000's two choices, picked by $4016's bit 2: as board 99
            # has them, the first, then the three fixed 8 KB, then the second
            prg = prg[:0x2000] + prg[0x4000:] + prg[0x2000:0x4000]
        inputs = chain(includes, game['inputs'])
        device = SEEN.get(name, 0x07 if 'vsnes_zapper' in inputs else 0x04)
        hardware = 4 if 'iceclmbj' in inputs else VS_HARDWARE.get('vsdual' if name in BOTH_BOARDS else init, 0)
        ppu = VS_MACHINES[game['machine']]
        if ppu is None:
            ppu = palette
        h = header(VS_MAPPERS[init], prg, chr_, 1, prg_nvram=0x800, chr_ram=0x2000 if init == 'vsvram' else 0,
                   ppu=ppu, hardware=hardware, device=device)
        out.append((name, game['parent'], h, prg + chr_))
    return out


def trim(origin, least):
    # A chip ROM_RELOADed to fill its region is there once
    while len(origin) > least and origin[:len(origin) // 2] == origin[len(origin) // 2:]:
        origin = origin[:len(origin) // 2]
    return origin


def playchoice_sets(path):
    games, sets, _ = parse(path)
    out = []
    for name, (regions, _) in sets.items():
        game = games.get(name)
        if name == 'playch10' or not game or game['init'] not in BOARDS or 'prg' not in regions:
            continue
        prg = trim(region(regions['prg']), 0x4000)
        chr_ = trim(region(regions['gfx2']), 0x2000) if 'gfx2' in regions else array('Q')
        mapper, mirroring, chr_ram, prg_ram = BOARDS[game['init']]
        h = header(mapper, prg, chr_, 2, mirroring, prg_ram=prg_ram * 1024, chr_ram=0 if chr_ else chr_ram * 1024,
                   device=0x08 if game['init'] == 'pc_gun' else 0x01)
        out.append((name, game['parent'], h, prg + chr_))
    return out


# src/boards/board.h's CABINET_MAPPER and its submappers, for the boards no NES 2.0 mapper number covers
CABINET = 0xFFE
MULTIGAMES = {'multigam': 0, 'multigmb': 0, 'multigmt': 1, 'multigm2': 2, 'multigm3': 2, 'sgmt1': 3, 'supergm3': 3}
DISPLAYS = {'nesm8': 7, 'nesm8a': 8, 'nesm8b': 9}
BOXES = {'famibox': 5, 'famistat': 6}


def cabinet(h, submapper):
    return h[:8] + bytes([h[8] | submapper << 4]) + h[9:]


def roms(path):
    # A driver's sets' ROM regions, with ROM lists its sets share written out
    src = open(path).read()
    for m in re.finditer(r'^#define (\w+) \\\n((?:.*\\\n)*.*)\n', src, re.M):
        src = src[:m.end()] + src[m.end():].replace(m.group(1) + '\n', m.group(2).replace('\\\n', '\n') + '\n')
    temp = re.sub(r'ROM_START\((\w+)\)', r'ROM_START( \1 )', src)
    return parse_text(temp)[1]


def content(origin, unit):
    # A region without the empty space after its last chip, in whole units
    end = len(origin)
    while origin[end - 1] == NOWHERE:
        end -= 1
    return origin[:(end + unit - 1) // unit * unit]


def cabinet_sets(folder):
    out = []
    # The multigame boards: the games' ROMs, then the control program's by CPU address
    for name, (regions, _) in roms(folder + '/multigam.cpp').items():
        control = region(regions['maincpu'])[:0x10000 if MULTIGAMES[name] == 3 else 0x8000]
        prg = trim(content(region(regions['user1']), 0x20000), 0x4000) + control
        chr_ = trim(content(region(regions['gfx1']), 0x20000), 0x2000)
        # 8 KB of work RAM and, past it, the second 2 KB of CPU RAM; the super game boards' CHR RAM
        h = header(CABINET, prg, chr_, 0, 'v', prg_ram=0x4000, chr_ram=0x2000 if MULTIGAMES[name] == 3 else 0, device=0x01)
        out.append((name, 'multigam' if name == 'multigmb' else '0', cabinet(h, MULTIGAMES[name]), prg + chr_))
    # The VS. bootlegs: the 6502's ROM and the Z80's (twice, for a whole 16 KB), on an RP2C04-0004's colors
    for name, (regions, _) in parse(folder + '/vsnes.cpp')[1].items():
        if name in ('suprmriobl', 'suprmriobl2'):
            sub = region(regions['sub'])[:0x2000]
            prg, chr_ = region(regions['maincpu'])[0x8000:] + sub + sub, region(regions['gfx1'])
            h = header(CABINET, prg, chr_, 1, 'v', prg_ram=0x4000, ppu=5, device=0x04)
            out.append((name, 'suprmrio', cabinet(h, 10), prg + chr_))
    regions = roms(folder + '/cham24.cpp')['cham24'][0]
    prg, chr_ = region(regions['user1']), region(regions['gfx1'])
    out.append(('cham24', '0', cabinet(header(CABINET, prg, chr_, 0, 'v', device=0x01), 4), prg + chr_))
    # The bootleg's board is mapper 106
    regions = roms(folder + '/nes_arcade_bl.cpp')['smb3bl'][0]
    prg, chr_ = region(regions['maincpu']), region(regions['gfx'])
    out.append(('smb3bl', '0', header(106, prg, chr_, 0, 'v', prg_ram=0x2000, device=0x01), prg + chr_))
    # The displays: each game's PRG ROM as 32 KB, then their CHR ROMs
    for name, (regions, _) in roms(folder + '/nes_m8.cpp').items():
        prg = sum((region(regions['prg%d' % i]) for i in range(16)), array('Q'))
        chr_ = sum((region(regions['chr%d' % i]) for i in range(16)), array('Q'))
        h = header(CABINET, prg, chr_, 0, 'v', device=0x08)
        out.append((name, '0' if name == 'nesm8' else 'nesm8', cabinet(h, DISPLAYS[name]), prg + chr_))
    # The other display with no cartridges in it: only its own screen
    regions = roms(folder + '/nes_m82.cpp')['m82'][0]
    prg, chr_ = region(regions['maincpu'])[0xC000:], region(regions['ppu'])
    out.append(('m82', '0', header(0, prg, chr_, 0, 'v', device=0x01), prg + chr_))
    # The hotel boxes: the menu, then the 15 games in their slots
    for name, (regions, _) in roms(folder + '/famibox.cpp').items():
        prg, chr_ = array('Q'), array('Q')
        for spec in regions.values():
            origin = region(spec)
            code = origin[:-0x2000]
            prg += code if len(code) == 0x8000 else code + code
            chr_ += origin[-0x2000:]
        h = header(CABINET, prg, chr_, 0, 'v', prg_ram=0x4000, device=0x01)
        out.append((name, '0' if name == 'famibox' else 'famibox', cabinet(h, BOXES[name]), prg + chr_))
    return out


def main():
    folder = sys.argv[1]
    entries = vs_sets(folder + '/vsnes.cpp') + playchoice_sets(folder + '/playch10.cpp') + cabinet_sets(folder)
    print("// Made by tools/arcadesets.py from MAME's vsnes.cpp (Pierpaolo Prazzoli, Brad Oliver, Fabio Priuli),")
    print('// playch10.cpp (Ernesto Corvi, Brad Oliver), multigam.cpp, cham24.cpp and famibox.cpp (Mariusz')
    print('// Wojcieszek), nes_arcade_bl.cpp, nes_m8.cpp and nes_m82.cpp (kmg), BSD-3-Clause, and what running the')
    print("// sets showed: MAME's VS. System, PlayChoice-10 and cabinet sets, as the chip pieces (CRC, offset,")
    print('// length, where) that make an NES 2.0 image after the header.')
    print()
    pieces = []
    table = []
    for name, parent, h, origin in entries:
        first = len(pieces)
        k = 0
        while k < len(origin):
            if origin[k] == NOWHERE:
                k += 1
                continue
            crc, at = origin[k] >> 32, origin[k] & 0xFFFFFFFF
            n = 1
            while k + n < len(origin) and origin[k + n] == origin[k] + n:
                n += 1
            pieces.append((crc, at, n, k))
            k += n
        table.append((name, parent, h, len(origin), first, len(pieces) - first))
    print('static const struct ArcadePiece arcadePieces[] = {')
    for crc, at, n, to in pieces:
        print('\t{ 0x%08X, 0x%05X, 0x%05X, 0x%05X },' % (crc, at, n, to))
    print('};')
    print()
    print('static const struct ArcadeSet arcadeSets[] = {')
    for name, parent, h, size, first, count in table:
        parent = 'NULL' if parent in ('0', 'playch10') else '"%s"' % parent
        print('\t{ "%s", %s, { %s }, 0x%05X, %d, %d },' % (name, parent, ', '.join('0x%02X' % b for b in h), size, first, count))
    print('};')


main()
