# V.R. Technology VT02/VT03/VT09/VT369 ("OneBus", NES 2.0 mapper 256)

Behaviour notes for arqNES's OneBus board, gathered from MAME 0.289's `nes_vt_soc.cpp`,
`ppu2c0x_vt.cpp`, `nes_vt02_vt03.cpp` and `nes_vt09.cpp` (BSD-3-Clause) and the NESdev wiki's NES 2.0 Mapper 256
page. No code is taken from either.

## Memory

- One flash chip (1-32 MB) holds program and graphics. The CPU sees it in four 8 KB windows at
  $8000-$FFFF; the PPU fetches its pattern data from the same chip.
- $0000-$07FF RAM (mirrored to $1FFF), $6000-$7FFF RAM.
- VT09 and later (NES 2.0 extended console types 8-10): $0000-$0FFF RAM, mirrored to $1FFF. arqNES
  keeps the second 2 KB after the work RAM's 8 KB.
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

## Timer IRQ

- $4101 latch, $4102 reload and start, $4103 disable (and acknowledge), $4104 enable.
- $410B bit 7 clocks it from PPU A12 (0) or horizontal sync (1). MAME counts it once a line, as each
  of lines 0-223 ends, with rendering off too: it decrements and, once below zero with the IRQ enabled
  and the picture shown, holds the CPU's IRQ until $4103. arqNES counts at dot 0 of lines 1-224 and
  tells the CPU how long the IRQ stays quiet, so a game waiting mid-frame takes it on its line.

## VT03 graphics

- $2010: bit 7 12-bit colours, bit 4 background extended banks, bit 3 sprite extended banks, bit 2
  16-colour sprites, bit 1 16-colour background, bit 0 16-pixel-wide sprites (with bit 2 the upper
  planes are the sprite's right half).
- A 16-colour tile's planes 2 and 3 follow its planes 0 and 1: pattern address bits above 3 move up one
  and bit 4 picks the pair ($2010 bit 6: interleaved bytes instead).
- Pens: plane bits go to pen bits 0, 1, 5 and 6, plus 4 x the attribute (none in extended
  background mode); sprites add $10. The palette has 128 pens: $3F00-$3F7F their low 6 bits,
  $3F80-$3FFF their high ones, together 12 bits (phase, luma, chroma nibbles) in colour mode, else
  the low byte is an NES colour.
- Extended banks: the pattern bank is shifted up 3 bits and the low 3 come from the attribute (and
  $4106 bit 0 or $2018 bit 3) for the background, OAM attribute bits 2-4 for sprites.
- arqNES draws a line again once the PPU has finished it, from the scroll and registers at its start;
  the PPU's own pass still makes the fetches and sprite 0 hits.
- 12-bit colours to RGB from NewRisingSun's measurements of the chip (as in MAME's VT03 palette).

## DMA

- $4034: bit 0 target ($2004 or $2007), bits 1-3 length (0: 256, 4-7: 16, 32, 64, 128), bits 4-7 the
  low nibble of the source address. $4014 then copies from page:nibble0. MAME does the copy at once;
  through the CPU's cycles, a game's four 256-byte nametable copies run past vblank.
- NTSC VT02/VT03 chips copying to the palette skip the first byte unless $2011 bit 7 is set; VT09
  copies alike in NTSC and PAL.
- The copy drives the source onto the address bus, so DMC fetches and $4016-$401F reads see it.

## Scrambled chips

- NES 2.0 submappers 1-5 (FCEUmm's and MAME's orders agree): which bank of $2012-$2017 each of those
  addresses reaches (1 and 5: 1 0 5 4 3 2; 3: 5 4 3 2 0 1; 4: 2 5 0 4 3 1), MMC3 commands 0-5 reversed
  (1), $4107/$4108 and commands 6/7 swapped (2).
- MAME's Waixing chips are submapper 5, or 1 with its $8000 order; Power Joy 2, Hummer 3, Sports 4.
- Some chips swap opcode bits 5 and 6 as they're fetched (MAME's VH2009 sets). No NES 2.0 submapper
  names this, so the arcade set list carries it.

## VT369 (extended console type 10)

From MAME's `nes_vt369_vtunknown_soc.cpp`, `ppu2c0x_vt.cpp`, `m6502_swap_op_d5_d6.cpp`, `vt3xx_spu` and
`vt369_adpcm.cpp`.

- $0000-$0FFF RAM; $1000-$1FFF the chip's 4 KB internal ROM (0 without one), carried as NES 2.0
  misc ROM. arqNES keeps a copy after the second 2 KB of RAM and the sound RAM ($4800-$4FFF, 2 KB).
- Opcode swaps: bits 5 and 6, or bits 1 and 4, on at reset; $4169 = 1 switches it off, 0 on.
- $2008-$3FFF aren't mirrors: $2008, $2010-$201F, $2020-$2024, $2040-$2049, $2050 registers, $3000-$3FFF
  the name tables.
- $2040-$2049 set up a handheld's LCD. Nobody knows what each means; MAME matches all ten, when
  $2049 is written, against the values a few sets write, for a window from the top left (160x128,
  128x160, or 200x200 as a guess). The frontend shows that window, with square pixels.
- $4130-$4137 (again at $4138): writing $4135 multiplies $4130-1 by $4134-5 into $4130-3; writing
  $4137 divides $4130-3 by $4136-7, quotient to $4130-3, remainder to $4134-5.
- $411C bit 6: program bank $4112 at $6000 instead of RAM. Bit 7: the CPU at 3x and the new DMA
  ($4014 with $4024 as the low source byte, 2-256 bytes). MAME only speeds up the CPU: the PPU, the
  APU and the sound CPU keep their clocks. Here the CPU's cycle is 4 master clocks instead of 12,
  with the APU and the sound CPU's clock on every third (NTSC only, as all these sets are).
- Reads MAME gives fixed values: $415C $F0, $41B7 4, $4199 2 (serial ready); $418A random.
- $4160-$4161 (12 bits): where the chip sees the flash start, in 8 KB, for program and graphics.
- $4034 also sets the new DMA's low source byte to its top four bits unless $201D bit 0 is set.
- With $2010 bit 7 set the palette's two halves are 15-bit RGB (blue in bits 0-4, red in 10-14).

### New video modes ($201E set)

- Tiles are packed, not planar: 4 bits a pixel (low nibble first, 32 bytes a tile) or with $201C's
  low bits 2, 8 bits (64 bytes). They come from the flash at $2020-$2021 x 8 KB, plus the attribute
  bits x 8 KB (16 KB for 8 bits); the pattern table bit in $2000 is ignored. $201C bit 2 is high
  resolution, which MAME draws by taking every other pixel and line of 16x16 8-bit tiles.
- Colours come from a separate 1 KB palette at PPU $3C00-$3FFF, written through $2007 and the VRAM
  DMA: two bytes of 15-bit RGB a pen, $3C00 for tiles (the pixel value, 0 drawn too) and $3E00 for
  sprites (4-bit pixels add the palette x 16). arqNES keeps it after the internal ROM.
- OAM is 512 bytes: $2004 and the OAM DMA write the half $2008 bit 0 picks, flipping it as the
  address wraps. 128 sprites, 4 bytes each, or with $201E bit 2 four tables of 128 (Y, tile,
  attributes, X). Attribute bits 2-4 are tile bits 8-10, bits 0-1 the palette. With $201D bit 3 set,
  bit 5 is palette bit 2 and bits 6/7 make X/Y negative; otherwise bit 5 puts the sprite behind
  tiles. Sprites are 8 pixels of 8 bits, 16 high with the tables; $201D bit 1 makes them 16 pixels
  of 4 bits, and with the tables, $201D bit 2 clear and $201C bit 4 set they're 4 bits from 32-byte
  tiles. The first sprite drawn on a pixel wins; none are dropped. Pattern data starts at
  $2022-$2023 x 8 KB. In high resolution 64 sprites of 8 bytes (Y, tile low/high, size and depth,
  palette, X), 4-32 pixels each way.

### Sound CPU

- A second 6502 on the 21.48 MHz crystal (12 cycles to the CPU's), held in reset until $4162 = $0D;
  any other value holds it again. It reads its vectors from the sound RAM: reset at $7FC, the
  interrupt at $7F8. Its map: $0000-$17FF its own RAM, $1800-$1FFF the sound RAM, $4000-$4FFF the
  internal ROM; nothing else reads back but its registers.
- Opcodes past the 6502's: $C2 PHX, $D2 PHY, $3C PLX, $34 PLY, $5A sets the data bank from A and $7A
  reads it back, $A7 and $BF load A from the flash at the data bank x 64 KB plus a zero-page pointer
  plus Y, or plus an absolute address plus X (from where $4160-$4161 put the flash's start), and $62
  adds an absolute byte and the carry to X.
- $2100-$2101 the timer's period; it ticks at the period / 8 Hz. $2102 bit 0 runs it (restarting
  it), bit 1 lets it interrupt.
- Writing $2206 (after $2205, high byte first) sums four 16-bit words there into $2210-$2211.
- Writing $2401 (after $2400) steps the six-byte ADPCM voice at that address in the sound RAM (lead,
  nibbles, volume, the last two outputs, position 0-47) and writes it back; its output times the
  volume is read at $2402-$2403.
- $2800-$2803 two 16-bit DACs, high byte first, the low byte playing it. MAME mixes each at a fifth
  of full scale.
- arqNES keeps its RAM after the extended palette and OAM, and runs it only as far as the CPU has
  gone, before the CPU touches the sound RAM or $4162. A loop back to where it was with the same
  registers and nothing written passes in whole turns until the timer's next tick.

## Mirroring

- $4106 bit 1 maps all four name tables to the page in bit 0 for reads only; writes still go to
  vertical (bit 0 clear) or horizontal mirroring.

## Power-on and controls

- The chip's SDK sample reads RAM it never wrote and expects it zero, as MAME starts it.
- MAME's built-in pads report 0 after their 8 buttons. With 1s, as an NES pad gives, DMC fetches that
  land on a $4016 read show a press on a menu that reads the pad once.
- MAME leaves the DMC IRQ unconnected; arqNES raises it as the 2A03 does.
- Per MAME's driver classes: wireless sensor sets read changing bits 3-4 on $4017; motion sensor
  sets changing values on $410F; the pinball reads a
  plunger pulse on $4016 bit 0 (low for as long as it's pulled, then high for 5 reads), Select on bit
  1, and Start, both flippers, $4016's last bit 2 inverted and a changing bit on $4017 bits 0-4; the
  mahjong panel has 10 rows, the first selected by $4016 bit 0 and the next by bit 1 falling, each
  row's first four keys on $4017 bits 1-4 with bit 1 low and its last four with it high.
  The changing bits come from a hash of the CPU cycle count, so a state replays them.

## Not yet

- $410D-$410F extra I/O beyond the motion sensors: the pinball's nudge, two sets' extra buttons and
  DIP switches. One set's pad wired in another bit order. The RS232 port.
- VT369: the name tables of two bytes a tile; sets on banked or serial flash.
- Sets MAME rearranges as it loads, or maps with RAM in the graphics space, and one whose TV part
  reads its handheld through $4017 in a way MAME doesn't know either.
