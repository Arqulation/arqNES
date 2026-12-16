# V.R. Technology VT02/VT03 ("OneBus", NES 2.0 mapper 256)

Behaviour notes for arqNES's OneBus board, gathered from MAME 0.289's `nes_vt_soc.cpp`,
`ppu2c0x_vt.cpp` and `nes_vt02_vt03.cpp` (BSD-3-Clause) and the NESdev wiki's NES 2.0 Mapper 256
page. No code is taken from either.

## Memory

- One flash chip (1-32 MB) holds program and graphics. The CPU sees it in four 8 KB windows at
  $8000-$FFFF; the PPU fetches its pattern data from the same chip.
- $0000-$07FF RAM (mirrored to $1FFF), $6000-$7FFF RAM.
- $2000-$2007 are the usual PPU registers (mirrored every $20, not every 8); $2010-$201F are the
  SoC's own and don't touch the PPU's.

## CPU banking ($4100-$410B)

- $4100: bits 4-7 are the outer 2 MB bank of the program (address bits 21-24, as 8 KB banks << 8),
  bits 0-3 the same for graphics (address bits 21-24).
- $4107, $4108, $4109: 8 KB banks for $8000 (or $C000), $A000, and $C000 (or $8000).
  $410A is a fourth bank used when $410B bit 6 is set.
- $4105 bit 6 swaps $8000 and $C000 (MMC3's PRG mode); bit 7 inverts the pattern halves (MMC3's
  CHR A12 inversion). With $410B bit 6 clear the swapped-away window holds bank $FE.
- $E000-$FFFF is always bank $FF.
- $410B bits 0-2 pick how many low bits of each bank number come from the register and how many
  from $410A (0: 6 bits, ..., 6: none, 7: all 8).
- $4106 bit 0: mirroring (0 vertical, 1 horizontal); bit 1: one-page mode (bit 0 the page). MAME
  applies one-page mode to rendering only.

## MMC3 compatibility ($8000-$FFFF writes while $410B bit 3 is clear)

- $8000 (even): bank select; its low 3 bits pick the target, the byte also goes to $4105.
- $8001 (odd): bank data. Targets 0-5 are the PPU's six pattern bank registers (by default R0, R1
  to the 2 KB banks, R2-R5 to the 1 KB ones), 6 and 7 go to $4107 and $4108.
- $A000: mirroring into $4106 bit 0. $C000/$C001/$E000/$E001: IRQ latch, reload, disable, enable.
- Submappers scramble which register each of these reaches.

## Graphics banking ($2012-$201A)

- $2016, $2017: 2 KB banks (low bit from the PPU address's A10) for $0000/$0800.
- $2012-$2015: 1 KB banks for $1000-$1C00. $4105 bit 7 swaps the halves.
- $2018 bits 4-6: graphics address bits 18-20. $201A bits 0-2 pick how many high bits of the bank
  come from $201A's own top bits instead (0: none, 1: 1, 2: 2, 4: 3, 5: 4, 6: 5; 3 and 7 invalid).
- Address = $4100 low nibble << 21 | $2018 bits 4-6 << 18 | bank << 10 | offset.
- $2010 bits 1-2 turn on VT03's 4-bit-per-pixel background and sprites (data interleaved, read at
  twice the address); bits 3-4 select its extended modes. Not done yet.

## Timer IRQ

- $4101 latch, $4102 reload and start, $4103 disable (and acknowledge), $4104 enable.
- $410B bit 7 clocks it from PPU A12 (0) or horizontal sync (1). MAME counts it once a line while
  rendering, before line 224: it decrements and, once below zero with the IRQ enabled, holds the
  CPU's IRQ until $4103.

## Not yet

- $4034 VRAM DMA (with an NTSC-only off-by-one when it writes the palette), VT03 4-bit modes and
  palette, $410D-$410F extra I/O, $4119 region flag, the RS232 port.
