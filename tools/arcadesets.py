#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later
# Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE.
#
# arcadesets.py <MAME's src/mame/nintendo/vsnes.cpp> <MAME's src/mame/nintendo/playch10.cpp>
#     > src/arcade-sets.inc
# MAME's VS. System and PlayChoice-10 sets, each as the pieces of its chips (CRC, offset, length) that
# make an NES 2.0 image after its header, for src/arcade.c. Everything comes from MAME's two drivers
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
# The sets are MAME's VS. UniSystem and DualSystem machines and the PlayChoice-10 boards in BOARDS.
import re
import sys

# Facts MAME's drivers don't give, seen running the sets in arqNES: sets whose first player's stick is
# read from $4017 only, so that a pad there (0x05: arqNES swaps the pads) starts and plays them and one
# on $4016 only starts them
SEEN = {'rbibb': 0x05, 'rbibba': 0x05}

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
    src = open(path).read()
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


def region(spec):
    # Where each byte of a region comes from: (chip CRC, offset in the chip), or None
    size, ops = spec
    origin = [None] * size
    crc, length, used = None, 0, 0
    for op in ops:
        if op[0] == 'load':
            _, at, crc, length = op
            used = length
            origin[at:at + length] = [(crc, k) for k in range(length)]
        elif op[0] == 'reload':
            _, at, n = op
            origin[at:at + n] = [(crc, k) for k in range(n)]
        else:
            _, at, n = op
            origin[at:at + n] = [(crc, used + k) for k in range(n)]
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
        chr_ = region(regions['gfx1']) if 'gfx1' in regions else []
        if 'sub' in regions:
            # A DualSystem: the second board's 32 KB and CHR after the first's
            prg += region(regions['sub'])[-0x8000:]
            chr_ += region(regions['gfx2'])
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
        hardware = 4 if 'iceclmbj' in inputs else VS_HARDWARE.get(init, 0)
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
        chr_ = trim(region(regions['gfx2']), 0x2000) if 'gfx2' in regions else []
        mapper, mirroring, chr_ram, prg_ram = BOARDS[game['init']]
        h = header(mapper, prg, chr_, 2, mirroring, prg_ram=prg_ram * 1024, chr_ram=0 if chr_ else chr_ram * 1024,
                   device=0x08 if game['init'] == 'pc_gun' else 0x01)
        out.append((name, game['parent'], h, prg + chr_))
    return out


def main():
    entries = vs_sets(sys.argv[1]) + playchoice_sets(sys.argv[2])
    print("// Made by tools/arcadesets.py from MAME's vsnes.cpp (Pierpaolo Prazzoli, Brad Oliver, Fabio Priuli)")
    print("// and playch10.cpp (Ernesto Corvi, Brad Oliver), BSD-3-Clause, and what running the sets showed:")
    print("// MAME's VS. System and PlayChoice-10 sets, as the chip pieces (CRC, offset, length, where) that")
    print('// make an NES 2.0 image after the header.')
    print()
    pieces = []
    table = []
    for name, parent, h, origin in entries:
        first = len(pieces)
        k = 0
        while k < len(origin):
            if origin[k] is None:
                k += 1
                continue
            crc, at = origin[k]
            n = 1
            while k + n < len(origin) and origin[k + n] == (crc, at + n):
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
