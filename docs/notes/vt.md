# V.R. Technology VT02/VT03/VT09/VT32/VT42xx/VT369 ("OneBus", NES 2.0 mapper 256)

Behaviour notes for arqNES's OneBus board, gathered from MAME 0.289's `nes_vt_soc.cpp`,
`ppu2c0x_vt.cpp`, `nes_vt02_vt03.cpp`, `nes_vt09.cpp`, `nes_vt32_soc.cpp`, `nes_vt42xx_soc.cpp`, `nes_vt32.cpp`,
`nes_vt42xx.cpp` and `rp2a03_vtscr.cpp` (BSD-3-Clause) and the NESdev wiki's NES 2.0 Mapper 256 page. No code is
taken from either.

## Memory

- One flash chip (1-32 MB) holds program and graphics. The CPU sees it in four 8 KB windows at
  $8000-$FFFF; the PPU fetches its pattern data from the same chip.
- $0000-$07FF RAM (mirrored to $1FFF), $6000-$7FFF RAM.
- VT09 and later but the VT32 (NES 2.0 extended console types 8-10): $0000-$0FFF RAM, mirrored to $1FFF. arqNES
  keeps the second 2 KB after the work RAM's 8 KB.
- A PAL chip has the PAL clones' timing (the CPU at 1/15 of 26.6 MHz, vblank from line 291), as MAME
  has it. With a PAL NES's, from line 241, a game that turns NMIs on before its picture is caught by one
  already due and hangs in it.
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
- It works as the MMC3's does: a write to the latch doesn't stop it, and a line after it runs out it
  starts over from the latch as it is then. Unmodified MMC3 games on these consoles need that, and
  lines 224-239 counted, for a second split. MAME stops it at a latch write and at line 224.
- $410B bit 7 clocks it from PPU A12 (0) or horizontal sync (1). arqNES counts either at dot 0 of lines
  1-240, with rendering off too (the IRQ then stays off), and tells the CPU how long the IRQ stays
  quiet, so a game waiting mid-frame takes it on its line. Once it has run out with rendering off, it
  raises no IRQ until $4101-$4104 is written again. That is inferred: one menu starts its games with the
  timer on, and one of them never masks IRQs and has no handler, while other games break if the IRQ
  comes with rendering off. MAME raises it as soon as rendering is on. An MMC3 would also count the line before the
  picture; V.R. Technology's own demo splits cleanly without it, and some VT09 menus with it.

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
- OAM keeps attribute bits 2-4, which a 2C02 doesn't store, through $2004 and the OAM DMA.
- arqNES draws a line again once the PPU has finished it, from the scroll and registers at its start;
  the PPU's own pass still makes the fetches and sprite 0 hits. On sprite 0's lines its fetches read
  the 16-colour and extended-bank tiles (through the read hook), or a title waiting on the hit hangs.
  A 16-colour pixel of either counts by any of its four planes: a game waits for a hit from a sprite
  drawn in the last two alone. MAME counts a sprite's first two.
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
- $2040-$2049 set up a handheld's LCD; no documentation of them is known. Every set traced writes
  $2040 = the panel's width and $2043 = half its height: 160x128, 128x160 and 220x176 panels (one MAME
  guessed at 200x200 is 220x176), and 240 lines on the TV consoles. With $2044 at $FF and $2042 at 0
  the menus drawn for the panel fill its size from the top left exactly, one pixel a pixel. Other
  values of the two come with pictures drawn for the whole screen, and MAME notes the handhelds
  shrink those to the panel by dropping pixels; how $2041, $2042 and $2044 pick the pixels isn't
  known (in two sets' 160x128 shrink, $2041 + $2042 = $60, the 96 columns dropped). $2045-$2049
  aren't known either. arqNES shows the window when the panel has fewer than 240 lines, $2042 = 0
  and $2044 = $FF, as $2049 is written, with square pixels; otherwise on a panel it shrinks the whole
  picture to the panel's size, dropping rows and columns evenly (an option shows it whole).
- A 128x160 window holds a menu drawn a quarter turn round (the text runs up the screen) in every
  set that sets one up; on those handhelds the games use the same panel as 160x128, so the panel is
  landscape and arqNES turns the window back to 160x128. The window doesn't say how the d-pad
  is wired: the sets with MAME's rotated controls have it a quarter turn round too (Right is the
  game's Down, Down its Left), the others' menus take it as it is. Two of the rotated sets draw the
  whole picture that way with no window; MAME notes their screen stretches it to landscape, so
  arqNES turns it back and shows it at 4:3.
- $4130-$4137 (again at $4138): writing $4135 multiplies $4130-1 by $4134-5 into $4130-3; writing
  $4137 divides $4130-3 by $4136-7, quotient to $4130-3, remainder to $4134-5.
- $411C bit 6: program bank $4112 at $6000 instead of RAM. Bit 7: the CPU at 3x and the new DMA
  ($4014 with $4024 as the low source byte, 2-256 bytes). MAME only speeds up the CPU: the PPU, the
  APU and the sound CPU keep their clocks. Here the CPU's cycle is 4 master clocks instead of 12,
  with the APU and the sound CPU's clock on every third (NTSC only, as all these sets are).
- Reads MAME gives fixed values: $415C $F0, $41B7 4, $4199 2 (serial ready); $418A random.
- $4160-$4161 (12 bits): where the chip sees the flash start, in 8 KB, for program and graphics.
- $2000 bit 7 reads as set through the vertical blank. MAME returns nothing there; programs in eight
  sets wait on it with a loop until it's clear and one until it's set, and one hung for good without it.
- Ports: $414A and $414B with $4148 their direction, $4152 and $4153 with $4150 (bit set: output).
  A port reads the last value written on its output bits and the pins on the rest; the directions read
  back. Games change single bits with read-modify-write, so a port that reads $FF breaks them.
- Boards wire some of the ports past the chip: to the flash's top address lines (A25 from $4152 or
  $411E bit 0, A25-A26 from $41E6 bits 0-1, A24 from port $4139 bit 1 with $4138 its direction or from
  $410F bit 5, the chip's own addresses then wrapping within 16 MB), or to a chip. arqNES keeps which in NES 2.0 byte
  13's high nibble (board/onebus.c vt369Bank()).
- $410B bits 4-5 make $8000-$FFFF writes act as MMC1 (2) or UNROM (3), as a VT32's $411D does. MAME
  ignores them; every game one board's menu starts with them set is written for that mapper, and none of
  the others is. MMC1 starts afresh as the mode is entered. A VT32 and a VT42xx board's menus start
  their UNROM games the same way. Only 3 counts on those and the VT09: programs written for them set
  $410B to $E0 and go on using the MMC3 registers.
- On the board with A24 on $410F bit 5, pattern banks past 16 MB ($4100 bit 3) are 8 KB of CHR RAM. Its
  menu sets the bit for the games that upload their patterns, and for no others. So do the menus of
  VT32 and VT42xx boards with a 16 MB flash.
- One protection chip is bit-banged like I2C: a start, a command byte and an 8-bit parameter each with
  a ninth clock, a stop, 20 rising clocks in all; it then shifts out 256 minus the parameter with its
  nibbles swapped. A table read from one such chip is exactly that, and the games check the answer the
  same way.
- Two boards have a chip at $70 on an I2C bus on port $414B (bit 7 SCL, bit 6 SDA). Their menus copy 60
  bytes from its register $C1 on to $0106 and call them to write $2001, $2000, $2005, $2003 and $2006, to
  read $4017 and $4016, and to wait. Nobody has dumped it; arqNES's stand-in is written from the calls.
- $201E bit 4 alone leaves the NES's picture on; bits 0-3 choose the new modes. $2012-$2017 start as 4, 5,
  6, 7, 0 and 2: a menu picks its 8 KB of patterns by $201A alone.
- The sound CPU's opcode $B7 is LDA bank:absolute,Y (3 bytes), as $BF is with X.
- A 24C04 EEPROM (512 bytes) on $4152 (bit 2 SCL, bit 3 SDA) and $4153 (bit 3 SDA in): device byte
  $A0 with bit 1 the address's bit 8, 16-byte page writes, sequential reads. It's the set's save, blank
  ($FF) at first; the game formats it and marks it with $AA $55 at $1FE. arqNES keeps it in work RAM
  after the sound CPU's RAM (byte 13's high nibble 10).
- Some boards' menus call the internal ROM where MAME's set lists none; arqNES takes it from another
  set's files that list it. One board's 8-pin chip is taken as another's: its menu reads it with the
  same routine for the same entries, and the two flashes share 124 of their 128 64 KB blocks. That's
  an inference, not a dump.
- An 8-pin serial ROM of 256 bytes: with its select low it takes an 8-bit command and after $20 or $30
  shifts out its bytes from the first, a bit a rising clock. The menus copy it to RAM and run it.
  arqNES carries its dump as misc ROM after the internal ROM's 4 KB.
- One board with a serial ROM drives an ILI9335 LCD controller from the GPIO ports and takes the
  panel's frame signal as an NMI each vertical blank while $2050 bit 0 is set, whatever $2000 bit 7
  says. Its chip answers command $10 with one byte for the parameter after it (start, command, 8
  clocks, parameter, 8 clocks out). Only the answers to the four parameters its menu sends are known,
  from MAME's table of observed values; the chip's function isn't (byte 13's high nibble 9).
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
  palette, X), 4-32 pixels each way. Writing a page to $4201 copies 512 bytes from it into the
  whole OAM; menus in high resolution load their sprites only that way (MAME does the same and
  marks it unconfirmed).
- $201C = $12 with $201D = $09, $201E = $0F, $2020 bit 4 and $2022 = $08: name tables of two bytes a
  tile (a 12-bit tile, 64 bytes a row in one 2 KB table, the vertical table 30 rows further), no
  attributes, $2000's pattern table bit adding 256 tiles. The combination is from the one set that
  uses it, the meaning from MAME's drawing of it.

### Sound CPU

- A second 6502 on the 21.48 MHz crystal (12 cycles to the CPU's), held in reset until $4162 = $0D;
  any other value holds it again. The CPU reads the sound RAM as 0 while $4162 is 0: worked out from a
  game whose reset vector points there, so that a BRK takes it to its real start in the IRQ vector (MAME
  reads the RAM). The sound CPU reads its vectors from the sound RAM: reset at $7FC, the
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

## Chips with $4FFx registers

- MAME's vt4ffx chips: a VT369's video and registers without its internal ROM, and GPIO at
  $4FF0-$4FFA that the sets only write. They swap other opcode bits: 4 and 5, 6 and 7 with 1 and 2, 4
  and 5 with 1 and 2, or 6 and 7, on at reset. $411C = $05 switches the swap off, $07 or $87 (bits
  4-5) or $C5 (bits 6-7 and 1-2) on again; on these chips it sets neither the fast mode nor the $6000
  bank, as MAME has it. A chip that starts with bits 4-5 takes $C5 too, then swapping 6-7 and 1-2: some
  of one set's games write it and go on in code scrambled that way (MAME ignores it there). The chips swapping bits 4-5, 6-7 with 1-2 or 6-7 keep the VT03's 12-bit
  colours with $2010 bit 7 (their menus' art reads right only that way); the others have 15-bit RGB.

## VT32 (extended console type 9) and VT42xx

- A VT42xx is a VT09 (console type 8) with $412C. A VT32 is a VT09 with more, below.
- $412C: general-purpose lines, some wired to the flash's top address bits on bigger sets. They replace
  the chip's own top bits over a 16 MB window (32 MB with only A25 wired). arqNES keeps the wiring in
  NES 2.0 byte 13's high nibble, which the standard leaves 0: 1 none, 2 bit 0 on A25, 3 bit 2 on A24, 4
  bit 1 on A24, 5 bits 0 and 1 on A25 and A24, 7 bit 0 on A25 for the program and bit 1 for the pattern
  data. $412C and $412D read a cartridge switch, 0 by default.
  A learning console's menu computes 7's two bits, and bits 2 and 3 the same way for a flash twice as big.
- $412B is $412C's direction (bit clear: input; nesdev wiki, mapper 270). A VT09 handheld with a
  cartridge slot writes $412B = $61 and reads $412C bit 2, a strap; high, it writes $C0, $A0, $80 to
  $411E (write-only, an encryption control on later chips per mapper 296) and reads each back to pick
  its LCD's setup, and with the last 0 it sets $2010 bit 6, the other 4bpp tile order. arqNES's 6 is
  that board: no lines on the flash, pin 2 high, and the rest of $4020-$5FFF reading 0 as above. MAME
  reads $412C as 0 and patches the program to set bit 6 instead.
  For console type 3 the loader reads byte 13 only as the extended type, never as VS. PPU or hardware
  (a VS. hardware type of 4 would hold Start, and boot one set past its menu).
- VT32 and VT42xx: the PPU at $2000-$2007 alone, no mirrors (a write to $2008 would turn NMIs off),
  and $4020-$5FFF read 0 where nothing answers.
- VT32: 2 KB of RAM, mirrored to $1FFF as on the NES. MAME has 8 KB without mirrors, but NES games on
  these boards write a flag at one address and wait on it at its mirror, and no VT32 program needs more.
- VT32 opcodes are XORed with a key as they're fetched. $411E = $05 gives the next key $A1, $07 $7E,
  $00 and $C0 none; the key changes as a JMP, JMP () or BRK opcode is fetched (unscrambled). Reset
  clears it. $411E = $C0 also swaps the bits of pattern data read from the flash (to bits 3, 5, 6, 0,
  7, 1, 2, 4 from the top).
- VT32 $411D bits 0-1: $8000-$FFFF writes act as MMC1 (1), UNROM (2) or CNROM (3) onto the chip's
  banks instead of MMC3. MMC1: five writes of bit 0 (bit 7 resets, setting control bits 2-3); control
  into the mirroring ($4106 = mode ^ 2) and its PRG modes over the 8 KB windows, CHR banks into
  $2012-$2017. UNROM: $4107/$4108 = the bank's two halves. CNROM: the six pattern banks from bank x 8.
- VT32 $411D bit 2 or $4242 bit 0: 8 KB of CHR RAM in place of the flash (NES 2.0's CHR RAM size).
- VT32 PPU $3E00-$3EFF: the extended palette's first half, through $2007 or the VRAM DMA. Its second
  half is $3F00-$3FFF as written, before the PPU's mirroring of $3F10 onto $3F00.
- VT32 $201C = $0A, $2E or $6E: 16x16 tiles of 8-bit pixels. A tile is two name-table bytes (12-bit
  number), 16 to a row of 512 bytes, the next name table past the 16th; v picks the row, the tile's
  half (bit 5) and its line. Pixels are 256 bytes a tile at $2017 x 2 KB + $2018 x 32 KB + $4100's low
  nibble x 4 MB in the flash, read with no bit swap. A pixel with bit 7 set takes its 12-bit colour from
  the first half's low and high 128 bytes, others from the second half's; pixel 0 is the backdrop's
  colour and lets sprites show.
- VT32 $201C = $6D: two layers of 16x16 tiles of 4-bit pixels (128 bytes, the low nibble first), the name
  table's second byte's top four bits above the pixel's. The front layer is at $2017 and scrolls; the
  back one has the name table at $2400 and $2016's bank (stepped to animate it) and shows where the front
  pixel is 0. $2008 and $2009, which the one program using this writes as 0 each frame, may scroll it.
- VT32 $201C bits 2 and 5 ($2E, $6E, $6D): 32x32 sprites of 4-bit pixels, 512 bytes a tile with the low
  nibble first, 64 tiles from each of $2012-$2015 (2 KB steps, with $2018 and $4100 as above). Attribute
  bits 0-3 go above the pixel's four for a colour as the 8-bit tiles have; bits 5-7 are the NES's. How
  many the chip shows on a line isn't known; arqNES shows them all. MAME draws them as 8x8 ones. All this
  was worked out from the programs and their art.
- VT32 12-bit colours are RGB, red in the low 4 bits, blue in the high.
- VT32 reads: $4119 0 (also PAL), $4132 and $4134 latches, $414A random.
- VT32 sample voices (worked out from the programs that use them; MAME has none): two of unsigned 8-bit
  samples from the flash, ended by $FF. $4012, $4035 bits 0-6 and $4036 are the start in 64-byte steps,
  low to high, from the flash's own start and not through the program banks. $4033 bit 7 plays, bit 4 the
  first voice and bit 3 the second: one that's off starts, one that's playing goes on. $4014 bits 0 and 1
  read which play. The first's rate is the DMC's ($4010), the second's $4032 + 1 cycles a sample. $4031
  and $4038 set their levels.
- $4033 bit 6 in place of bit 7 ($50 the first voice, $48 the second) plays a 4-bit form up to the bytes
  00 00 FF, a nibble a sample, the high one first: IMA ADPCM with 12-bit levels, steps 0-56 of IMA's
  table, and sizes 0-7 moving the step by -1, -1, -1, -1, 1, 2, 4 and 6. Each voice starts from level and
  step 0. The programs' samples end within 4 of 0 that way. $4039 bits 4 and 3 stop the two voices.

## Mirroring

- $4106 bit 1 maps all four name tables to the page in bit 0 for reads only; writes still go to
  vertical (bit 0 clear) or horizontal mirroring.
  In the MMC1 mode they go to the page: a game that uses the MMC1's one-page mirroring fills its
  screen through it.

## RAM on the bus

- One VT03 board has 8 KB of RAM on the bus at 20 MB, where its game points a pattern bank to write
  tiles through $2007. MAME maps it there from what the game does; the real decode isn't known.
  arqNES marks it with 8 KB of CHR RAM in the header and maps those pages to it.
- Another has 64 KB at 1 MB, for program and pattern banks alike (MAME's map). arqNES marks it with
  128 KB of work RAM in the header, the RAM its second half; with $410B bit 3 set the CPU's
  $8000-$FFFF writes reach it instead of the MMC3 registers.

## Flash wiring

- Some boards wire the flash's address or data lines to the chip in another order (an 8-bit flash's
  data bits permuted, a 16-bit one's bytes swapped, pairs or rings of address lines exchanged). MAME
  rearranges those dumps as it loads them. arqNES keeps each board's wiring as the flash pin each
  moved CPU address line reaches and the flash bit each CPU data line reads, and builds the image in
  the CPU's order; each wiring gives the same bytes as MAME's load.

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
  row's first four keys on $4017 bits 1-4 with bit 1 low and its last four with it high. The game
  draws its hand as 14 tiles 16 pixels apart from x 8, their letters at y 193-199 and the tiles at
  y 202-224; the controller's mark goes by that.
  The changing bits come from a hash of the CPU cycle count, so a state replays them.
- $410E-$410F read 16 extra input pins, 0 where MAME wires nothing. The pinball's nudge on pin 15;
  one casino set's buttons 3, 5 and 4 on pins 12, 14 and 15, low when pressed, its other pins high;
  one family's X button on pin 0 (low when pressed) and switches on pins 1-7, off but for the
  difficulty slider on pins 5-6 (3 easy, 2 normal, 1 and 0 hard), which the Cart Jumper sets.
  arqNES gives them X, Y and L, which then aren't turbo buttons.
- One set's pad reports Up and Down where an NES pad's A and B report, and A and B where Up and Down
  do.
- One TV unit reads its handheld's keypad as a Family BASIC keyboard ($4016 bit 0 resets to row 0,
  bit 1 picks the column, $4017 bits 1-4 low for keys down, 10 rows). Its games test 10 matrix
  positions: up 56, down 30, left 24, right 27, OK 62, pause 0, and actions 29, 53, 61 and 69 (row * 8
  + column, Family BASIC order). 29 and 69 do the same in every game, as do 53 and 61: two action
  buttons, each at two keys. arqNES puts OK on A, pause on Start and the actions on B and Y. A keyboard
  works too.
- $410D sets each extra port (four bits of $410E-$410F) as input or output (bit 0) and enabled
  (bit 1); an output port reads back what was written.
- One party game has a drawing pad and a 16-character text LCD:
  - The pad is a resistive panel on an ADC0832. $410F bits 0-3 drive the panel (0111 to check for a
    touch, which reads under $32 on channel 0; 0110 X on channel 0; 1001 Y on channel 1); bit 5 is
    the ADC's chip select (low), bit 4 its clock and bit 6 its data in. Its data out is on the
    built-in pad's Up line, read as $4016's fifth bit, and the pen's tip switch is on Down.
  - The LCD is an HD44780 with its data on $410E and $4016's bit 0 on RS, bit 1 on R/W and bit 2 on
    E; its 16 characters are two halves of 8 at $00 and $40. A falling E latches $410E only if R/W
    was low while E was high: the game changes RS as E falls and leaves E high after its busy polls.
  - The game draws readings of 0-255 at x 4-241 and y 41-187 on screen. arqNES takes the pen from a
    touch or the mouse (its button is the tip), scaled to that area so the pen lands under the
    pointer, and shows the LCD at the picture's foot while R is held.
- $4114-$4115 and $411A-$411B are an RS-232 port, which MAME names but doesn't run and no set needs.
- Five sets for motion controllers never start a sound channel and are silent, in MAME too. They send
  a separate chip their sound over $410F bits 0-3, a nibble at each edge of $4016 bit 2, which the
  chip acknowledges. The flash has the sounds: 8-byte frames of 21 3-bit codes (bit 2 the sign), low
  bits first, the last bit 0. The program that decodes them is the chip's own and wasn't dumped, and
  no usual ADPCM's step table decodes them cleanly.
  Another set leaves $4015 at 0 once a game starts and sends numbers out on $410E instead.
- MAME's VT DMC fetches read 0, so its DMC is silent; arqNES fetches the bytes, and sets that play
  sampled music or voices sound where MAME's don't.

## Not yet

- What that family's other switches change.
- VT369: sets on banked or serial flash. Whatever the EEPROM board drives with $4153 writes (sound,
  MAME guesses).
- Dumps that lack part of their flash: one has a stuck address line (each even byte repeats the odd
  one), and one is 32 MB of a console whose menu starts games in 94 different megabytes, through a
  wireless pad's receiver on $414A-$414B.
- One console's SD card slot: its built-in games run without it.
