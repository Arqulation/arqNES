# Mapper 301 (board "8157")

Behaviour notes for a clean-room rewrite. Everything below is what arqNES does today. Where another
source says something else, the difference is listed near the end. arqNES's behaviour is the one to
reproduce, except for A8, which follows NESdev (see the A8 decision below).

## The board

An address-latch multicart. A write anywhere in $8000-$FFFF stores the address lines; the data
byte does not matter. The latched address picks 16 KB PRG banks inside 128 KB blocks, picks one of
three ways to fill $C000-$FFFF, and sets horizontal or vertical mirroring. On carts of 512 KB or
less, a solder pad decides whether one latch bit turns all of $8000-$FFFF into open bus. CHR is
8 KB and is not banked (CHR RAM on the known carts).

### Which images get this board

| Image | Board used |
|---|---|
| NES 2.0 mapper 301 | this board |
| UNIF board name "8157" (any prefix) | not this board: it is turned into mapper 242 and runs on arqNES's mapper 242 board |

Source: arqNES's current behaviour, no other source found.

## CPU memory map

| CPU range | What the CPU sees |
|---|---|
| $4020-$7FFF | Nothing. Reads give open bus (the last value on the data bus). There is no work RAM, and writes here are ignored. |
| $8000-$BFFF | One 16 KB bank of PRG ROM, from the latch (table below). Read only. |
| $C000-$FFFF | One 16 KB bank of PRG ROM, from the latch and its mode bits (table below). Read only. |

In the pad case (below) both $8000-$BFFF and $C000-$FFFF read as open bus instead.

## PPU memory map

| PPU range | What the PPU sees |
|---|---|
| $0000-$1FFF | 8 KB CHR bank 0, always. Writable when the image has CHR RAM. |
| Name tables | Set by A1 of the latch: 0 vertical, 1 horizontal. Left unchanged in the pad case. |

## The latch

Every write to $8000-$FFFF replaces the whole latch with the address written. The shared handler
keeps the data byte too, but this board never uses it. There are no bus conflicts. Writes below $8000 do nothing.

### Address bits

| Address bit | Meaning |
|---|---|
| A0 | ignored |
| A1 | mirroring: 0 vertical, 1 horizontal |
| A2, A3, A4 | inner 16 KB bank, bits 0 to 2 of the bank number at $8000-$BFFF |
| A5, A6 | outer 128 KB block, bits 3 and 4 of both bank numbers |
| A7 | $C000 mode, low bit |
| A8 | the 512 KB outer bank: bit 5 of both bank numbers (a step of 32 banks); also the bit the solder pad acts on |
| A9 | $C000 mode, high bit |
| A10 to A14 | ignored |
| data bits 0 to 7 | ignored |

### 16 KB bank numbers

Banks are counted from 0 at the start of PRG ROM.

| Bank number bit | Bank at $8000-$BFFF | Bank at $C000-$FFFF |
|---|---|---|
| 0, 1, 2 | A2, A3, A4 | from the mode table below |
| 3, 4 | A5, A6 | A5, A6 |
| 5 | A8 | A8 |
| 6 and up | 0 | 0 |

### $C000 mode

| A9 | A7 | Bank number bits 0 to 2 at $C000-$FFFF | In effect |
|---|---|---|---|
| 0 | 0 | all 0 | the first 16 KB bank of the selected 128 KB block |
| 0 | 1 | A2, A3, A4, the same as at $8000 | the same bank in both halves (a 16 KB game) |
| 1 | 0 | all 1 | the last 16 KB bank of the selected 128 KB block |
| 1 | 1 | all 1 | the same as the row above |

### Wrapping, and what A8 does to the banks

The finished bank number goes to the framework's mapping helper, which takes it modulo the number
of 16 KB banks in PRG ROM. So A8 adds 32 to both bank numbers before that wrap. In practice:

| PRG ROM size | A8 = 1, pad setting 0 | A8 = 1, pad setting not 0 |
|---|---|---|
| Power of two, 512 KB or less | Adding 32 wraps back to the same bank: A8 changes nothing. | Pad case: open bus (below). |
| 1 MB | A8 selects the upper 512 KB. | Pad ignored: same as the column to the left. |
| A size that is not a power of two | Whatever adding 32 gives after the modulo. | Pad case if 512 KB or less; otherwise the same as the column to the left. |

Decided in review: A8 follows NESdev's 512 KB outer bank. The earlier arqNES code put A8 at bank
bit 6, a 1 MB step, so a 1 MB cart could never reach its upper 512 KB. On the one known dump
(512 KB) both give the same banks, because the step wraps away.

## The solder pad (open-bus case)

The pad matters only when all three of these hold after a latch update:

| Condition | Value |
|---|---|
| A8 of the latch | 1 |
| PRG ROM size | 512 KB (524,288 bytes) or less |
| Pad setting | anything other than 0 |

Then:

- Both halves, $8000-$FFFF, are unmapped. Every read there gives open bus, including the reset,
  NMI and IRQ vectors.
- Mirroring is not touched by this update. It stays as the previous update left it.
- The latch still holds the new address. The next update (a write or a soft reset) works
  everything out again from it, using the pad setting of that moment.
- A later write with A8 = 0 maps the banks again in the normal way.

The pad setting is the framework's solder-pad value: the frontend's setting if one is chosen, else
a value known for that dump, else 0. The list of known values holds no mapper 301 dump today (its
entries are for another board), so the default is 0 and the open-bus case never happens unless the
user picks a setting. Any non-zero setting
counts the same.

The board marks the cart as having pads every time it updates its banks, from power-on on. Because
of that the frontend offers the pad option, shows its notice, and does a hard reset when the option
changes.

Source: the pad's existence, that it only matters on carts of 512 KB or less, and that it chooses
between wrapped ROM data and open bus: NESdev Wiki, NES 2.0 Mapper 301, revision of 26 May 2020
(oldid 7777). That the whole of $8000-$FFFF goes open bus, that mirroring is left alone, and that
any non-zero setting counts: arqNES's current behaviour, no other source found.

## Power-on, reset and save states

| Event | Latch | What the CPU and PPU see afterwards |
|---|---|---|
| Power-on or hard reset | cleared to 0 | $8000-$BFFF bank 0, $C000-$FFFF bank 0, vertical mirroring (this overrides the header's mirroring), CHR bank 0. A8 is 0, so never the pad case. |
| Soft reset (Reset button) | kept | Banks and mirroring worked out again from the kept latch, so the same banks as before. If the pad case was on, it stays on, and the CPU fetches its reset vector from open bus. |
| Loading a save state | restored | The same banks, open bus and mirroring as when the state was saved, whatever the pad setting is now. A state holds the mapped banks and the name-table setup as well, and a load puts them back as saved; the update routine does not run. |
| Pad option changed in the frontend | cleared (the frontend hard-resets) | As power-on. |

Source: arqNES's current behaviour, no other source found. Other sources clear the latch on a
soft reset (see below).

## Where other sources differ

| Source | What it says | arqNES today |
|---|---|---|
| NESdev Wiki, NES 2.0 Mapper 301, 2018-2020 revisions (oldid 7776 and 7777) | Same bit layout: A1 mirroring, A2-A4 inner bank, A5-A6 128 KB outer bank, A7 and A9 pick bank 0, the same bank, or bank 7 for $C000. But A8 "selects the 512 KiB outer PRG-ROM bank". CHR is 8 KB of CHR RAM. Says nothing about reset. | The same: A8 is the 512 KB outer bank. |
| NESdev Wiki, NES 2.0 Mapper 301, current | Since 21 August 2025 the page redirects to INES Mapper 242. The edit summary says the one known dump runs well on mapper 242. | arqNES keeps its own mapper 301 board. |
| NESdev Wiki, INES Mapper 242 | A0 picks 32 KB in the NROM modes. A7 set gives an NROM mode whatever A9 is. A8 swaps in solder pads for CPU A0-A4 on reads. All latch bits clear on reset. | A0 ignored. A9 wins over A7. A8 as above. Latch kept on soft reset. |
| FCEUmm src/ines.c:787 and src/boards/301.c:27-59 | Mapper 301 is a different board ("K-3003", with a register at $5000-$5FFF). | Not used: arqNES's own board answers for 301 first. |
| FCEUmm src/unif.c:504 and src/boards/242.c:30-76 | UNIF "8157" runs as mapper 242. Its menu pads replace low address bits on reads (242.c:57-63) instead of giving open bus. Reset clears the latch and steps the pad (242.c:73-76, src/boards/asic_latch.c:44-48). | See the NESdev 242 row. |
| Nestopia source/core/board/NstBoardBmc8157.cpp:88-139 | A7 is ignored: $C000 is bank 0 or bank 7 of the block, chosen by A9. No A8 bank bit. With its DIP in the default position, A8 makes every $8000-$FFFF read return $FF, on carts of any size. A soft reset turns that off until the next write. | Open bus instead of $FF, only on carts of 512 KB or less, default pad 0, and the pad case survives a soft reset. |

## The framework the new code plugs into

The board is one entry in the discrete-board table. An entry gives the mapper number, a write
window (here $8000-$FFFF), flags and an update routine. This entry sets the flag that makes the
shared write handler keep the address written, and no others: no bus conflicts, no work RAM at
$6000 (so $6000-$7FFF stays unmapped), and not the pad-read flag (this board uses no read hook; it
unmaps instead). The shared write handler stores the data byte and the address for every write in
the window and then calls the update routine. The shared reset clears the state record on a hard
reset only, maps 32 KB bank 0 and CHR bank 0, then calls the update routine, which runs again after
a soft reset (a state load puts the saved banks back without it). The update routine maps the halves with prg16, unmaps with
nesUnmapPrg, sets mirroring with nesSetMirroring (horizontal or vertical), reads the pad with
jumperSetting, and sets the hasJumper flag to mark the cart as having pads. The mapping helpers take
bank numbers counted from 0 and wrap them modulo the bank count. Reads of an unmapped page give
open bus without any help from the board.
