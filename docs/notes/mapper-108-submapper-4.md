# Mapper 108, submapper 4

Behaviour notes for a clean-room rewrite. Everything below is what arqNES does today. Where another
source says something else, the difference is listed near the end. arqNES's behaviour is the one to
reproduce.

## The board

Mapper 108 covers several boards that run Disk System games from a cartridge. Submapper 4 is one
of them. It has CHR ROM of 16 KB or less, the last 32 KB of PRG ROM fixed at $8000, and an 8 KB
window of PRG ROM at $6000. There is one known cartridge.

### Which images get this board

| Image | Board used |
|---|---|
| Mapper 108 with submapper 4 | this board |
| Mapper 108 with any other submapper (0 to 3, or 5 and up) | not this board: arqNES's separate mapper 108 board, the one taken from FCEUmm |
| UNIF board name "BB" (any prefix) | not this board: it is turned into mapper 108 with no submapper |

Source: arqNES's current behaviour, no other source found. NESdev Wiki (INES Mapper 108) gives
the UNIF name UNL-BB to both submapper 2 and submapper 4.

## CPU memory map

| CPU range | What the CPU sees |
|---|---|
| $4020-$5FFF | Nothing. Reads give open bus (the last value on the data bus). |
| $6000-$7FFF | One 8 KB bank of PRG ROM. Until the first "full" write since power-on (see below), this is the last 8 KB bank of PRG ROM. After it, it is the 8 KB bank the register names. Read only. |
| $8000-$FFFF | The last 32 KB of PRG ROM. Never changes. Read only. |

There is no work RAM. No write anywhere changes ROM contents.

## PPU memory map

| PPU range | What the PPU sees |
|---|---|
| $0000-$1FFF | One 8 KB CHR bank, chosen by the register. Banks are counted from 0 at the start of CHR. |
| Name tables | The mirroring from the header. The board never changes it. |

## The register

The board takes writes from $8000-$FFFF only. Writes to $4020-$7FFF are ignored: they change no
state and are not stored anywhere. There are no bus conflicts: the data byte is used exactly as the
CPU wrote it.

Address bits A0 to A11 do not matter. A12, A13 and A14 sort each write into one of two kinds.

| Write range | A14 | A13 | A12 | Kind of write |
|---|---|---|---|---|
| $8000-$8FFF | 0 | 0 | 0 | full |
| $9000-$9FFF | 0 | 0 | 1 | CHR bit only |
| $A000-$AFFF | 0 | 1 | 0 | full |
| $B000-$BFFF | 0 | 1 | 1 | CHR bit only |
| $C000-$CFFF | 1 | 0 | 0 | full |
| $D000-$DFFF | 1 | 0 | 1 | CHR bit only |
| $E000-$EFFF | 1 | 1 | 0 | full |
| $F000-$FFFF | 1 | 1 | 1 | full |

In words: a write is full when A12 is 0, and every write to $F000-$FFFF is full too. The other
three 4 KB ranges ($9000, $B000, $D000) give a CHR-bit-only write.

What each kind of write does:

| Kind | 8 KB bank number for $6000 | 8 KB CHR bank number | "Written" flag |
|---|---|---|---|
| full | set to the whole data byte (bits 0 to 7) | set to the whole data byte (bits 0 to 7) | set |
| CHR bit only | unchanged | set to data bit 0 alone, so 0 or 1; data bits 1 to 7 are dropped | unchanged |

Notes on the table:

- A CHR-bit-only write replaces the whole CHR bank number. It does not keep the upper bits of an
  earlier full write. After it the CHR bank is exactly 0 or 1.
- Bank numbers are not masked. The whole byte is passed on, and a number past the end of the ROM
  wraps around: it is taken modulo the number of 8 KB banks (the framework's mapping helper does
  this). With 16 KB of CHR ROM, odd numbers give bank 1 and even numbers give bank 0.
- The "written" flag only matters for $6000. While it is clear, $6000-$7FFF shows the last 8 KB
  bank of PRG ROM, whatever bank number is stored. Once it is set, $6000-$7FFF shows the stored
  bank number, including bank 0. Only a hard reset clears it.
- Writes have no other effect: no IRQ, no sound, no mirroring change.

Source: the split of addresses into the two kinds, and what each kind sets, follow the heuristic on
NESdev Wiki, INES Mapper 108, section "Heuristics". The "written" flag, the last-8 KB start at
$6000 and the unmasked bank numbers are arqNES's current behaviour, no other source found.

## Power-on, reset and save states

| Event | Stored $6000 bank | Stored CHR bank | "Written" flag | What the CPU and PPU see afterwards |
|---|---|---|---|---|
| Power-on or hard reset | cleared to 0 | cleared to 0 | cleared | $6000: last 8 KB bank. $8000: last 32 KB. CHR: bank 0. Mirroring: from the header. |
| Soft reset (Reset button) | kept | kept | kept | The same banks as just before the reset. |
| Loading a save state | restored | restored | restored | The same banks as when the state was saved. A state holds the mapped banks and the name-table setup as well, and a load puts them back as saved; the update routine does not run. |

Source: arqNES's current behaviour, no other source found. NESdev Wiki says only that $6000 is
fixed to the last 8 KB on this submapper.

## Odd cases

- CHR RAM instead of CHR ROM: the same rule applies against the CHR size. With 8 KB the bank
  always wraps to 0.
- PRG ROM smaller than 32 KB: the mapping helper repeats the ROM to fill $8000-$FFFF. "Last 32 KB"
  means the last 32 KB bank as the helper counts it, which is the last 32 KB for any power-of-two
  size of 32 KB or more.
- Nothing here depends on a solder pad or DIP switch.

Source: arqNES's current behaviour, no other source found.

## Where other sources differ

| Source | What it says | arqNES today |
|---|---|---|
| NESdev Wiki, INES Mapper 108, "Submapper 4" | $6000-$7FFF is fixed to the last 8 KB. The register only selects the CHR bank, from anywhere in $8000-$FFFF. | $6000 switches after the first full write. Only full writes set the whole CHR bank; the other ranges set bit 0 only. |
| FCEUmm src/boards/bb.c:37-58 (UNIF "BB") | Masks both bank numbers to 2 bits. Only A12 = 0 gives a full write, so $F000-$FFFF is a CHR-bit-only write. $6000 starts at 8 KB bank 3, not the last bank. No "written" flag. | Unmasked numbers, $F000-$FFFF is full, starts at the last 8 KB bank. |
| FCEUmm src/boards/108.c:37-54 | One board for all of mapper 108: writes only at $8000-$8FFF and $F000-$FFFF, they set only the $6000 bank, and CHR is always bank 0. | arqNES still uses this file for the other submappers, not for submapper 4. |
| Nestopia source/core/board/NstBoardWhirlwind.cpp:36-53 | Mapper 108 takes writes at $8FFF only and they set the $6000 bank. | Not followed. |

## The framework the new code plugs into

The board is one entry in the discrete-board table. An entry gives the mapper number, a write
window (here $8000-$FFFF), flags (whether the latch keeps the address written, bus conflicts, work
RAM at $6000, and solder pads; this board sets none), the board's update routine and a display
name. The table lookup must match mapper 108 only when the submapper is 4, and return nothing for
any other 108, so that the registry falls back to the FCEUmm board. This board's writes need their
own case in the shared write handler, ahead of the generic "latch the value and address" path,
because the two kinds of write store different things. The shared reset clears the board's state
record on a hard reset only, then calls the update routine, which must map every range itself
($6000 with prg8, $8000-$FFFF with nesMapPrg at 32 KB, CHR with chr8). The mapping helpers take bank
numbers counted from 0 and wrap them modulo the bank count; a negative number counts from the end,
so the last bank is minus one. The same update routine runs after a soft reset; a state load puts
the saved banks back without it. For old save states to keep loading, keep the three values where the shared state record holds
them today: the $6000 bank in byte 0 (the first latched value), the CHR bank in byte 1 (the second
latched value), and the flag, as 0 or 1, in byte 4 (the outer register). Bytes 2 and 3 (the latched
address) are not used by this board and stay 0.
