# Mapper 538 (board "60-1064-16L")

Behaviour notes for a clean-room rewrite. Everything below is what arqNES does today. Where another
source says something else, the difference is listed near the end. arqNES's behaviour is the one to
reproduce.

## The board

A cartridge conversion of a Disk System game. It has 128 KB of PRG ROM in 8 KB banks, ROM (not
RAM) at $6000-$7FFF, one register, and 8 KB of CHR RAM that is not banked. There is one known
cartridge.

Which images get this board: NES 2.0 mapper 538, any submapper. Source: arqNES's current
behaviour, no other source found.

## The register

| Item | Behaviour |
|---|---|
| Write window | $C000-$DFFF (A15 = 1, A14 = 1, A13 = 0). A0 to A12 do not matter. |
| What is stored | The whole data byte, bits 0 to 7. |
| Bus conflicts | None: the byte is used exactly as the CPU wrote it. |
| Writes elsewhere | Ignored, including $6000-$BFFF, $E000-$FFFF and the Disk System sound registers at $4040-$4092. |

Source: the window: NESdev Wiki, NES 2.0 Mapper 538 ("$C000-$DFFF, write", mask $E000). Using the
whole byte and no bus conflicts: arqNES's current behaviour, no other source found.

## CPU memory map

All banks are 8 KB and counted from 0 at the start of PRG ROM. Every bank number goes through the
framework's mapping helper, which takes it modulo the number of 8 KB banks.

| CPU range | 8 KB bank shown |
|---|---|
| $4020-$5FFF | Nothing. Reads give open bus (the last value on the data bus). |
| $6000-$7FFF | The odd bank of the pair of banks the value names: the value itself when it is odd, the bank above it when it is even. Read only: there is no work RAM, and writes here change nothing. |
| $8000-$9FFF | The even bank of that pair: the value itself when it is even, the bank below it when it is odd. One exception: when the value is odd and bit 3 of it is clear (low four bits 1, 3, 5 or 7), bank 10 instead. |
| $A000-$BFFF | The third-last bank of PRG ROM. Fixed. |
| $C000-$DFFF | The second-last bank of PRG ROM. Fixed. |
| $E000-$FFFF | The last bank of PRG ROM. Fixed. |

Notes:

- The register value is used whole, all 8 bits, and is not masked to 4 bits. With 128 KB of PRG
  ROM (16 banks) the wrap makes bits 4 to 7 drop out, so only the low 4 bits matter, as the table
  below shows.
- "Bank 10" is counted from the start of PRG ROM, not from the end. It is a fixed number, the same
  whatever the upper bits of the register hold.
- Only bits 0 and 3 of the value decide the bank-10 exception; bits 4 to 7 play no part in it.

For the known 128 KB ROM, by the low 4 bits of the register value:

| Low 4 bits of the value | $6000-$7FFF | $8000-$9FFF |
|---|---|---|
| 0 | 1 | 0 |
| 1 | 1 | 10 |
| 2 | 3 | 2 |
| 3 | 3 | 10 |
| 4 | 5 | 4 |
| 5 | 5 | 10 |
| 6 | 7 | 6 |
| 7 | 7 | 10 |
| 8 | 9 | 8 |
| 9 | 9 | 8 |
| 10 | 11 | 10 |
| 11 | 11 | 10 |
| 12 | 13 | 12 |
| 13 | 13 | 12 |
| 14 | 15 | 14 |
| 15 | 15 | 14 |

$A000, $C000 and $E000 then hold banks 13, 14 and 15.

Source: the bank rule and this table: NESdev Wiki, NES 2.0 Mapper 538 (its table and its rule
agree with the above). Fixed banks counted from the end of PRG ROM: arqNES's current behaviour
(NESdev gives the absolute numbers 13, 14 and 15, which are the same for 128 KB).

## PPU memory map

| PPU range | What the PPU sees |
|---|---|
| $0000-$1FFF | 8 KB CHR bank 0, always (CHR RAM on the known cartridge, writable). |
| Name tables | The mirroring from the header. The board never changes it. |

Source: CHR: NESdev Wiki, NES 2.0 Mapper 538 ("8 KiB unbanked CHR-RAM"). Mirroring from the
header: arqNES's current behaviour (NESdev says it is hard-wired to vertical; see below).

## Power-on, reset and save states

| Event | Register | What the CPU sees afterwards |
|---|---|---|
| Power-on or hard reset | cleared to 0 | $6000 bank 1, $8000 bank 0, then the last three banks. CHR bank 0. Mirroring from the header. |
| Soft reset (Reset button) | kept | The same banks as before the reset. |
| Loading a save state | restored | The same banks as when the state was saved. A state holds the mapped banks and the name-table setup as well, and a load puts them back as saved; the update routine does not run. |

Source: arqNES's current behaviour, no other source found. NESdev does not give a power-on state.

## Things the board does not have

- No IRQ.
- No sound. The Disk System sound writes are ignored (see below).
- No solder pad or DIP switch.
- No battery or save RAM.

## Where other sources differ

| Source | What it says | arqNES today |
|---|---|---|
| NESdev Wiki, NES 2.0 Mapper 538 | Mirroring is hard-wired to vertical. Only the low nibble of the value counts. The game still writes the Disk System sound registers, so an emulator could play that sound. | Header mirroring. Whole byte, which gives the same banks on 128 KB. No Disk System sound. |
| FCEUmm src/boards/datalatch.c:478-496 | Write window $C000-$CFFF only. Its bank numbers assume a different order of banks in the image: $6000 is half the value (rounded down) plus 8, $8000 comes from a 16-entry table, and the fixed banks are 14, 7 and 15. It sets vertical mirroring and turns on Disk System sound at power-on. | Window $C000-$DFFF, the NESdev numbering, header mirroring, no sound. |

## The framework the new code plugs into

The board is one entry in the discrete-board table. An entry gives the mapper number, a write
window (here $C000-$DFFF), flags and an update routine. This entry sets no flags: the latch keeps
the data byte, there are no bus conflicts, no pads, and no work RAM at $6000. Because the window
starts at or above $8000 and the work-RAM flag is off, the shared reset does not map work RAM, so
the update routine maps ROM at $6000 itself. The shared write handler stores the data byte (and the
address, unused here) for every write in the window and calls the update routine. The shared reset
clears the state record on a hard reset only, maps 32 KB bank 0 and CHR bank 0, then calls the
update routine, which runs again after a soft reset (a state load puts the saved banks back without
it). The update routine maps
each 8 KB range with prg8 and CHR with chr8. The mapping helpers take bank numbers counted from 0,
wrap them modulo the bank count, and read a negative number as counted from the end (minus one is
the last bank, minus three the third-last).
