# What each test ROM checks, in hardware terms

Written Dec 22, 2026 from the readmes and assembly in the nes-test-roms collection, and from AccuracyCoin's README (README only; its source and ROM code
were not opened). blargg's tests were passed on real consoles unless noted, so their numbers are measurements.

**Counting.** "At +n" = the bus access happens n CPU cycles after the write to $4017 (write cycle = 0). LDA/STA abs access on their 4th cycle. blargg writes
the same number as "at n". **get/put** as in cpu-cycle-order.md. "Short-delay write" = a $4017 write that takes effect 3 cycles later (on a put); a write on a
get takes 4 (cycles to the frame counter's first state). sync_apu (blargg) leaves the CPU so that a $4017 write an even number of cycles later is a short-delay one.

Contents: 1 apu_test · 2 apu_reset · 3 blargg_apu_2005.07.30 · 4 pal_apu_tests · 5 dmc_dma_during_read4 · 6 sprdma_and_dmc_dma · 7 dmc_tests ·
8 cpu_interrupts_v2 · 9 read_joy3 · 10 apu_mixer · 11 cpu_reset · 12 AccuracyCoin · 13 numbers in one place · 14 open questions

Result reporting: the newer blargg ROMs (apu_test, apu_reset, cpu_interrupts_v2, cpu_reset, apu_mixer) put text at $6004 on, a status at $6000
($80 running, $81 press reset after at least 100 ms, 0 passed, 1 or more = failure code) and $DE $B0 $61 at $6001-3 (the readmes print the last as "G1"). The 2005
and PAL sets show and beep a code: 1 = passed, 2 or more = failure.

## 1. apu_test (NTSC, 8 ROMs)

Length indexes used: $18 loads 2, $28 loads 4, $38 loads 6.

### 1-len_ctr: length counters, run for each of the 4 channels
Channel set to $4000+4c = $11 (constant volume, not halted), only that channel enabled.

| Code | Check |
|---|---|
| 2 | channel enabled, length 2 loaded: $4015 bit reads 1 |
| 3 | 30 ms later: bit reads 0 |
| 4 | $4017=$00, load 2, $4017=$80 twice: each write clocks the length at once, bit 0 |
| 5 | load 2, $4017=$00 twice: no clock, bit 1 |
| 6 | load 2, $4015=0: bit 0; enabling again: still 0 |
| 7 | with the channel disabled a load is ignored: bit 0, also after enabling |
| 8 | halt bit set ($4000+4c = $B0: bits 7 and 5, so the triangle's halt in bit 7 is set as well), load 2, two $80 writes: bit still 1 |

### 2-len_table: all 32 entries, all 4 channels
Load entry, clock by $4017=$C0 (length - 1) times, bit must read 1; one more clock, bit 0.
Table in index order: 10,254,20,2,40,4,80,6, 160,8,60,10,14,12,26,14, 12,16,24,18,48,20,96,22, 192,24,72,26,16,28,32,30.

### 3-irq_flag ($4015 bit 6)

| Code | Check |
|---|---|
| 2 | $4017=$40, 20 ms: clear |
| 3 | $4017=$80, 20 ms: clear |
| 4 | $4017=$00, 20 ms: set |
| 5 | set, then read again: the first read cleared it |
| 6 | flag set, then $4017=$00 and $80 written: still set |
| 7 | flag set, then $4017=$40 (and then $00): clear |

### 4-jitter

| Code | Check |
|---|---|
| 2 | write $00, read at +29830: clear, whatever the write's phase |
| 3 | read at +29832: set, whatever the phase |
| 4 | two measurements an even number of cycles apart, read at +29831: same result |
| 5 | two an odd number apart: different results |

So at +29831 the flag is set for a write on a put and still clear for one on a get (first set at +29832 there).

### 5-len_timing (synchronised, short-delay write; each of the 4 channels)
Bit read at the cycle named: must still be 1 at "too soon", 0 one cycle later.

| Codes | Mode, clock | Still 1 at | 0 at |
|---|---|---|---|
| 2, 3 | 0, first length clock | +14915 | +14916 |
| 4, 5 | 0, second | +29831 | +29832 |
| 6, 7 | 0, third | +44745 | +44746 |
| 8, 9 | 1, first (after the immediate one) | +14915 | +14916 |
| 10, 11 | 1, second | +37283 | +37284 |
| 12, 13 | 1, third | +52197 | +52198 |

Differences: 14916, +14916, +14914 in mode 0 (sequence period 29830); 14916, +22368, +14914 in mode 1 (period 37282). In mode 1 codes 8-9 load 2, and the $80 write itself
is one of the two clocks; codes 10-13 load 4 with 0 or 1 extra $C0 write before.

### 6-irq_flag_timing (synchronised)

| Code | Check |
|---|---|
| 2 | read at +29830: clear |
| 3 | read at +29831: set |
| 4 | read at +29832, then again (at +29836): set again, so a set comes after the first read's clear |
| 5 | read at +29833, then at +29837: clear, so no set after +29833 |

The flag is set on three cycles in a row: +29831, +29832, +29833.

### 7-dmc_basics (rate $F, 54 cycles per bit, 432 per byte)
Sample of zero bytes, $4013=1 gives 17 bytes. "D n" = wait n byte times.

| Code | Check |
|---|---|
| 2 | start 17 bytes; D10 active (bit 4 = 1); D10 more: 0 |
| 3 | start, D20, stop, start: length is 17 again (active at D10, ended at D20) |
| 4 | after the end, $10 to $4015 starts again |
| 5 | $10 written at D10 of a playing sample changes nothing: ended by D20 |
| 6 | $00 at D10: bit 4 reads 0 at once |
| 7 | $4013 changed after the start doesn't alter this sample; the next one uses it (33 bytes: active at D30, ended at D36) |
| 8 | $4010=$0F: bit 7 stays 0 at the end |
| 9 | $4010=$8F: bit 7 is 0 after the start, 1 at D20 |
| 10 | reading $4015 leaves bit 7 set |
| 11 | $10 to $4015 clears bit 7 |
| 12 | $4010=$0F clears bit 7; $8F after it doesn't bring it back |
| 13 | loop ($4F): still active at D100; $00 stops it at once |
| 14 | loop + IRQ bit ($CF): bit 7 never set, also not after the stop |
| 15 | loop off then on again in mid-sample: keeps looping (D100) |
| 16 | loop at D(17*3+10), then loop off: still active and no IRQ then; ended with bit 7 set by D10 more |
| 17 | loop, $4013 changed to 33 bytes at D(3*17+10): used at the next restart. After D10, loop off, D23: active, no IRQ; D10 more: ended, bit 7 set |
| 18 | $4013=0: 1 byte. At D4 not active |
| 19 | one-byte buffer: start 17 bytes, wait for bit 4 = 0, wait D4 + 30 cycles (all silent), start a 1-byte sample: the very next instruction reads bits 7,4 = 1,0 (byte fetched at once, sample over, IRQ up). Starting again at once: active (buffer full, the fetch must wait), ended by D4 |

For 19 the check is `STA $4015` then `LDA $4015`, so the read is 4 cycles after the write. The load DMA (halt at +3 or +4, in the LDA) stretches it, and
bit 4 and bit 7 must be up to date at that read.

### 8-dmc_rates
For each rate: 17-byte sample from a synchronised DMC (within 7 cycles). $4015 read about P*8*17 - P - 65 cycles after the start: active; 90 later: ended. Codes 2r+2 "too short", 2r+3 "too long".
P = 428,380,340,320,286,254,226,214,190,160,142,128,106,84,72,54.

### Its helper `sync_dmc` [M as far as it works on the console]
Loop of 433 cycles, one longer than rate $F's byte time (432), with "4 DMC wait-states" counted in: a reload DMA takes 4 cycles there. Comment: writes to
memory in that loop would shift the timing (halt delayed by writes).

## 2. apu_reset (NTSC, 6 ROMs, each checks power-on and then reset)

| ROM | Code 2: power-on | Code 3: reset |
|---|---|---|
| 4015_cleared | program loads all length counters without writing $4015: low 4 bits read 0, so all channels are disabled | same after reset with $4015=$0F before |
| 4017_timing | printed count D is between 6 and 12 | same |
| 4017_written | acts as $4017=$00: at the second frame's end flag set and length gone (read 1 & $41 = $41, then bit 0 = 0) | last value written before reset is written again: after $40 mode 0 timing holds (second reset repeats it for $80, mode 1 timing) |
| irq_flag_cleared | first instruction reads $4015: bit 6 = 0 | same, although the flag was set (mode $00, 29850 cycles, then $80) before reset |
| len_ctrs_enabled | not halted: length 2 is over after 2 frames, all 4 | $4000, $4004, $400C = 0, $4008 = $FF before reset: after it squares and noise run out, the triangle doesn't. So its halt bit is kept |
| works_immediately | writes to $4017, $4015 and the channels in the first instructions work. $4015 & $DF: $1F at about 6000 cycles, $8F at about 8000 (DMC, 17 bytes at 432 = 7344, IRQ); & $4F: $0F just before the length ends, then low bits 0 200 cycles later | same after a reset |

- 4017_timing: D = number of cycles from the effective $4017 write to the first cycle of the first instruction. The ROM reads $4015 at the 29818th cycle and every 29831
  cycles after, starting to count down from 14 [worked out from the code]. Readme: hardware gives 9-12, "usually 9" after a minute off. Test accepts 6-12.
- 4017_written readme: at reset the IRQ inhibit bit "is sometimes cleared"; the ROM doesn't check that bit. Its logged reads after reset only use bit 0.
- D of 9-12 means the +29831 set (short delay) falls 29819-29822 cycles into the program.

## 3. blargg_apu_2005.07.30 (NTSC, 11 ROMs, square 1 only)

01 = apu_test 1 (codes 2-8; code 3 waits 250 ms). 02 = the length table (code 2, prints index byte, value found, right value). 03 = apu_test 3 (codes 2-7). 04 = jitter (codes 2-5, reads
at +29830, +29832, +29831, +29831). 07 = apu_test 6 (codes 2-5).

05 and 06, length timing: same read cycles as apu_test 5.

| ROM | Codes 2/3 | 4/5 | 6/7 |
|---|---|---|---|
| 05 mode 0 | 14915 / 14916 | 29831 / 29832 | 44745 / 44746 |
| 06 mode 1 | 14915 / 14916 | 37283 / 37284 | 52197 / 52198 |

### 08.irq_timing
"IRQ handler is invoked at minimum 29833 clocks after" the short-delay $00 write. Codes 2 too soon, 3 too late, 4 never. Two passes, one cycle apart.
Worked out from the code: in one pass a 2-cycle LDA # fills +29831 and +29832, in the other +29832 and +29833, each after a 2-cycle NOP, and the IRQ
must come right after the LDA both times. By the second-to-last-cycle rule:
- first pass: line low at the end of +29831 and not at the end of +29829;
- second: low at the end of +29832 and **not** at the end of +29830.
So /IRQ is first sampled low at the end of +29831, the cycle on which $4015 first reads set. Earliest interrupt sequence cycle 1: +29833.

### 09.reset_timing
As if $4017=$00 were written 9 to 12 cycles before the first instruction.

| Code | Check |
|---|---|
| 2 | $4015 must read exactly $00 in the first instruction |
| 3 | $4015 read on cycle 29818 of the program (counting from 0) must be $00 |
| 4 | read on cycle 29824 must be $40, and the next (29828) must be $00 |

With D = write to first cycle: D + 29818 <= 29830, D + 29824 >= 29833 (last set done before the read's clear), so 9 <= D <= 12. Both ends are tight.

### 10.len_halt_timing
$C0 write at +0 (mode 1, clocks the length from 2 to 1). $4000 written once more at the cycle named.

| Code | Write | Must be |
|---|---|---|
| 2 | halt ($30) at +14914 | not clocked: bit 1 |
| 3 | halt at +14915 | clocked: bit 0 |
| 4 | unhalt ($10) at +14914 | clocked: bit 0 |
| 5 | unhalt at +14915 | not clocked: bit 1 |

A halt write on the clock's cycle comes too late; one cycle before is in time. The clock's result is seen by reads from +14916 on (section 1, 5-len_timing).

### 11.len_reload_timing
Length 6 loaded; $4017=$40 at +0; $4003=$18 (2) at the cycle named; then count the clocks left.

| Code | Reload at | Count left | Meaning |
|---|---|---|---|
| 2 | +14914 | 1 | loaded 2, then clocked |
| 3 | +14916 | 2 | clocked, then loaded 2 |
| 4 | +14915, counter was 0 | 2 | loaded, not clocked |
| 5 | +14915, counter was 6 | 5 | load ignored, clocked |

(The source's comments say "write at 14915" for all four; the delays, 14908, 14910, 14909, 14909, put them at the cycles above.)

## 4. pal_apu_tests (PAL, 2A07; passed on a PAL NES)

Same codes as the 2005 set, with 09 missing. Times:

| ROM | PAL figures |
|---|---|
| 04 jitter | code 2: +33254 clear for either phase (comment says 33253); 3: +33256 set (comment 33255); 4, 5: read at +33255. The comments in this file are 1 off from the delays it uses (29826+3424+4 = 33254) |
| 05 mode 0 | 1 at / 0 at: 16629 / 16630, 33255 / 33256, 49883 / 49884 |
| 06 mode 1 | 16629 / 16630, 41567 / 41568, 58195 / 58196 |
| 07 flag | clear at +33254, set at +33255; read at +33256 is followed by a set; read at +33257 isn't. Set on +33255, 33256, 33257 |
| 08 IRQ | handler at minimum +33257. As on NTSC: /IRQ first sampled low at the end of +33255 |
| 10 halt | +16628 in time, +16629 too late |
| 11 reload | +16628 loaded then clocked; +16630 clocked then loaded; +16629 loaded if counter was 0, else ignored |

Mode 0 length period 33254, mode 1 41566 (58196 - 16630). The jitter rule (1 cycle more for the other phase) holds on PAL.

Readme's table of delays between steps (from the write; includes the write delay):

| | step 1 | 2 | 3 | 4 | 4 to next 1 |
|---|---|---|---|---|---|
| Mode 0 NTSC | 7459 | 7456 | 7458 | 7458 | 7458 |
| Mode 0 PAL | 8315 | 8314 | 8312 | 8314 | 8314 |

| | write to step 1 | 1 to 2 | 2 to 3 | 3 to 4 | 4 to 5 | 5 to 1 |
|---|---|---|---|---|---|---|
| Mode 1 NTSC | 1 | 7458 | 7456 | 7458 | 7458 | 7452 |
| Mode 1 PAL | 1 | 8314 | 8314 | 8312 | 8314 | 8312 |

Mode 0: envelope and linear on every step, length and sweep on 2 and 4, IRQ on 4. Mode 1 (its step 1 is the immediate clock): envelope on 1-4, length on 1 and 3, step 5 nothing.
The IRQ flag "is effectively set three clocks in a row, starting one clock earlier than shown". Step 1 of mode 1 as "1 cycle after the write" is a rounded view:
it isn't tested to the cycle here, and the frame counter's own delay is 3 or 4.

## 5. dmc_dma_during_read4 (NTSC, 5 ROMs)

Method: rate 0 (3424 cycles per byte), synchronised to one cycle; the code under test runs 5 times with the reload DMA one cycle later each time.
Code: NOP, NOP, the access, NOP, NOP. The middle (third) run has the DMA on the access cycle.

| ROM | Expected | Meaning |
|---|---|---|
| dma_2007_read (prints CRC, no pass/fail) | `11 22`, `11 22`, `33 44` or `44 55`, `11 22`, `11 22`; CRC 159A7A8F or 5E3DF9C4 | VRAM holds 11 22 33 44...; pair = value the halted LDX $2007 got, next read. 2 or 3 extra reads happen when the DMA halts the $2007 read; which one depends on CPU/PPU alignment at reset. None on neighbouring cycles |
| dma_2007_write (code from CRC 28F53CA4) | `22 11 22 AA 44 55 66 77`, five times | DMA near a $2007 write: one write only, none lost |
| dma_4016_read (CRC F0AB808C) | `08 08 07 08 08` | number of $4016 reads until a 1 comes, after the one under test. One bit lost in the third run: the controller got 1 extra clock, not 2 or 3 |
| double_2007_read (prints CRC) | first line `22 33 44 55 66`; second one of `22 44 55 66 77`, `22 33 44 55 66`, `02 44 55 66 77`, `32 44 55 66 77`; CRCs 85CFD627, F018C287, 440EF923, E52F41A5 | LDA $20F7,X with X=0 reads $2007 once; X=$10 reads twice on successive cycles. The second read is ignored by the PPU or not, by alignment |
| read_write_2007 (CRC 0F877C4B) | `33 11 22 33 09 55 66 77` twice | $2007 read one cycle before a write (STA $2007,X) equals a separate read then write |

A 4-cycle reload DMA has 3 CPU-side repeats (halt, dummy, alignment), then the real read. $2007 gets 3 extra reads, of which the PPU may drop one [NESdev DMA page].

## 6. sprdma_and_dmc_dma (NTSC, 2 ROMs, no source in the folder)

Read from the ROM code (blargg's, not AccuracyCoin) and its stored checksums. Each ROM runs 16 times (T+ 00 to 0F). A run: DMC at rate 0 is synchronised; `STA $4014` (page 7) is placed so that a
reload DMA falls near it, with the DMC DMA one cycle later against it at each T; the total time is printed in CPU cycles. OAM is compared with
the source page afterwards ("OAM differed" if not; attribute bits 2-4 masked). `STA $4014` is followed by `STA $0100`, then RTS.
"_512" is the same with the DMC 512 cycles later, so it meets the end of the OAM DMA.

Expected output. The ROM holds only CRC-32s (FBADA48D and F1A58F55). These tables were found by searching all sequences with OAM = 513/514 in turn and 1-4 cycles for the DMC in each run; each is by far the simplest
that gives the stored CRC and fits the DMA page's rules at all 16 points. [M through the CRC; solved here, not printed in any readme]

| T+ | 00 | 01 | 02 | 03 | 04 | 05 | 06 | 07 | 08 | 09 | 0A | 0B | 0C | 0D | 0E | 0F |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Printed, first ROM | 527 | 528 | 527 | 528 | 527 | 526 | 525 | 526 | 525 | 526 | 525 | 526 | 525 | 526 | 525 | 526 |
| OAM DMA | 513 | 514 | 513 | 514 | 513 | 514 | 513 | 514 | 513 | 514 | 513 | 514 | 513 | 514 | 513 | 514 |
| DMC cost | 4 | 4 | 4 | 4 | 4 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 | 2 |
| Printed, _512 | 525 | 526 | 525 | 526 | 524 | 525 | 526 | 527 | 527 | 528 | 526 | 527 | 527 | 528 | 527 | 528 |
| DMC cost | 2 | 2 | 2 | 2 | 1 | 1 | 3 | 3 | 4 | 4 | 3 | 3 | 4 | 4 | 4 | 4 |

(printed = 10 + OAM + DMC, 10 being the fixed code)
Reading it [I]:
- First ROM: up to T+04 the DMC halts a read before the $4014 write: 4 cycles, by itself. At T+05 its first halt try is the $4014 **write** itself: it fails, the DMC then
  halts together with the OAM DMA and costs 2. From T+06 on it falls inside: 2.
- _512: inside: 2; on the second-to-last OAM put: 1; on the last put: 3; then on `STA $0100`'s reads: 4; on its write: 3 (one try lost, alignment saved); after it: 4. Each case
  lasts two T values, because the OAM DMA moves in steps of 2 cycles against get/put.

## 7. dmc_tests (NTSC, 4 ROMs, no source or readme; to be heard or seen on a scope)

Read from the ROM code. Common part: $4017=$40, $4015=0, $4010=$00 (rate 0, 3424 cycles per byte, no loop, no IRQ; `status_irq` uses $80), $4012=$81 (sample at $E040),
$4013=1 (17 bytes), all sample bytes $55, so the DAC alternates +2, -2. $4011=$20, 25 ms (44750 cycles) wait, the test, 25 ms wait, $4011=$20, then a steady square tone.
No pass/fail is computed: compare the DAC waveform.

| ROM | Test part | Should show |
|---|---|---|
| buffer_retained | $4015=$10, then $4015=0 six cycles later | the first byte has been fetched by then (load DMA at +3/+4) and stays in the buffer: 8 bits of $55 are still played after the stop |
| latency | 4 times: $4011=$24, $4015=$10 6 cycles later, wait about 3940 cycles, $4011=$20, $4015=0, wait about 7700 cycles | delay between the start (step to $24) and the first DPCM change: until the running 8-bit output cycle ends, so 0 to 3424 cycles, other each time |
| status | start; loop on $4015 until bit 4 = 0; $4011=0 | when bit 4 drops relative to the output: at the last byte's fetch, with the buffered and the playing bytes still to come |
| status_irq | IRQ on; start; the IRQ comes about 30 ms later, within the common part's waits. In the handler: $4010=0, $4011=0 | when the DMC IRQ comes relative to the output: same moment as `status` |

"Should show" is [I] from the DMC's known behaviour; no reference recording is in the folder.

## 8. cpu_interrupts_v2 (NTSC, 5 ROMs)

### 1-cli_latency (frame IRQ held low, not acknowledged)

| Code | Check |
|---|---|
| 2 | RTI returns to the address as pushed (no +1) |
| 3 | $4017=$00 gives an IRQ with I clear |
| 4 | exactly one instruction runs after CLI before the IRQ |
| 5 | CLI, SEI: one IRQ, right after SEI |
| 6 | and the pushed flags have I set |
| 7 | CLI, PLP (setting I): one IRQ right after PLP |
| 8 | PLP (clearing), SEI: one, right after SEI |
| 9 | PLP, PLP: one, right after the second |
| 10 | CLI, RTI (setting I): none |
| 11 | an IRQ that isn't acknowledged keeps coming; no main code runs in between |
| 12 | RTI (clearing I) to an RTI: IRQ comes at once, no main code runs |

### 2-nmi_and_brk (CRC B0D44BB7)
NMI one cycle later on each of 10 lines. SEC... CLC, BRK, handler starts with SEC. Columns: flags pushed for NMI (with bit 1 forced), flags pushed for BRK.

| Lines | NMI | BRK | Meaning |
|---|---|---|---|
| 1 | 27 | 36 | NMI taken before CLC (C still set) |
| 2 | 26 | 36 | after CLC |
| 5 | 36 | 00 | BRK sequence with B set goes to the NMI vector; the BRK handler never runs |
| 2 | 27 | 36 | in the BRK handler, after its first instruction SEC |

Third column 00 on every line: BRK skips the byte after it. "Occasionally fails on NES due to PPU-CPU synchronization."

### 3-nmi_and_irq (CRC B7B2ED22)
Same for an IRQ, 12 lines. Code: LDA #1, CLC, then the IRQ.

| Lines | NMI | IRQ | Meaning |
|---|---|---|---|
| 1 | 23 | 00 | NMI before LDA #1 |
| 2 | 21 | 00 | after LDA #1 |
| 7 | 20 | 00 | after CLC: 2 positions as a plain NMI, 5 by hijacking the IRQ sequence [split: I]. B clear either way |
| 2 | 25 | 20 | IRQ handler started; NMI after its first instruction SEC |

IRQ = 00: the IRQ handler hasn't run (the NMI handler reads $4015 and so removes it).

### 4-irq_and_dma (CRC 43571959)
Frame IRQ at time +d into: NOP(0) NOP(1) LDA #7(2) STA $4014(4) NOP(7) NOP(8) NOP(9). Printed: offset of the return address.

| d | Return offset | Instruction that ended first |
|---|---|---|
| 0 | 0 | the one before |
| 1, 2 | 1 | NOP(0) |
| 3, 4 | 2 | NOP(1) |
| 5, 6 | 4 | LDA |
| 7 to 10 | 7 | STA $4014 |
| 11 to 526 | 8 | NOP(7), the one halted by the DMA |
| 527 | 9 | NOP(8) |

(tested: 0-13 and 524-527). [Worked out here:] raising d by 1 starts the code 1 cycle earlier against the APU, so the $4014 write changes phase. For odd d the DMA
is 513, for even d 514: the window of return 8 is 1 (the $4014 write) + DMA + 1 (NOP's fetch) = 516 for even d, 515 for odd, i.e. up to 526 and 525. Both fit; with
513 for even d line 526 would give 9, with 514 or less for odd d line 527 gives 9 as it should.
The $4014 write comes 29842 - d cycles after the short-delay $4017 write. So: short-delay phase = the phase that makes the OAM DMA 514 = put.
The source folder's 4-nmi_and_dma.s is the same IRQ test under another name; there's no ROM for it.

### 5-branch_delays_irq (one CRC per table)
CK = how many cycles before the instruction's end point the IRQ came, PC = low byte of the return address.

| Table (CRC) | Lines T+: CK PC |
|---|---|
| test_jmp (2A43A4DA) | NOP 2 04, 1 04; JMP 3 07, 2 07, 1 07; NOP 2 08, 1 08; JMP 3 08, 2 08, 1 08 |
| test_branch_not_taken (4D5A50A1) | CLC 2 04, 1 04; BCS 2 06, 1 06; NOP 2 07, 1 07; next 4 0A, 3 0A, 2 0A, 1 0A |
| test_branch_taken_pagecross (DD60A954) | CLC 2 0D, 1 0D; BCC 4 00, 3 00, 2 00, 1 00; LDA 4 03, 3 03, 2 03, 1 03 |
| test_branch_taken (B04DD9FC) | CLC 2 04, 1 04; BCC 3 07, 2 07; LDA abs **5** 0A, 4 0A, 3 0A, 2 0A, 1 0A; JMP 3 0A |

An n-cycle instruction normally owns n successive arrival times. The taken 3-cycle branch owns only 2; the third goes to the instruction after it. NMI does the same, the readme says; not tested.

## 9. read_joy3 (NTSC, 4 ROMs, DMC at rate $F, looping)

| ROM | Check |
|---|---|
| test_buttons | the fourfold read returns A, B, Select, Start, Up, Down, Left, Right, each alone, as pressed; needs a person |
| thorough_test | no button pressed. 1000 start delays, 1 cycle apart, for four full reads in a row, DMC running: at most 1 of the 4 may be wrong (2 or more fails), and the voted result is 0 |
| count_errors | prints conflicts out of 1000 fourfold reads; fails only if the voted result isn't 0. No fixed count expected |
| count_errors_fast | prints errors out of 1000 single reads; no pass/fail. A console shows some: a DMA on a $4016 read gives an extra clock |

One fast read: strobe 1, 0, then 8 times LDA $4016, AND #3, CMP #1, ROR zp, BCC (18 cycles per bit), 153 cycles in all, against 432 between DMAs. Bits 0 and 1 are merged (Famicom external pads are on bit 1).
Expectation for an extra clock: one bit lost, a 1 shifted in at the end.

## 10. apu_mixer (4 ROMs; by ear, from a fresh power-on)

Each beeps, plays, beeps. In between there should be near silence (noise: fades in and out with no tone). The channel plays a tone and the DMC DAC ($4011) plays its inverse.
Before each: DAC ramped to 127, triangle run to its 0 step (at power-on the triangle DAC is at 15).

| ROM | Setup | Values that must cancel |
|---|---|---|
| square | both squares, duty 2, period $06F (1792 cycles), sweeps off ($7F), all pairs of volumes in order of total 0-30, for DMC between 127 and a table value per pair | DAC drop from 127 by total: 0→0 ($7F), 1→$7B, 2→$77, 3→$74, 4→$70, 5→$6D, 6→$6A, 7→$67, 8→$64, 9→$61, 10→$5E, 11→$5C, 12→$59, 13→$57, 14→$54, 15→$52, 16→$50, 17→$4E, 18→$4C, 19→$4A, 20→$48, 21→$46, 22→$44, 23→$42, 24→$41, 25→$3F, 26→$3E, 27→$3C, 28→$3B, 29→$39, 30→$38. The DAC level depends only on the sum of the two volumes |
| triangle | $400A=$37, period 56, 32 steps; DAC base from 86 down to 0 | per triangle step value 0-15: 0,3,6,8,11,14,17,19,22,25,28,30,33,35,38,41 DMC units |
| noise | shortest period, volume switched 0/v every 896 cycles | v = 15 to 0: 13,12,11,10,9,9,8,7,6,5,4,4,3,2,1,0 DMC units; and v = 15 against 13 units over the DAC's whole range |
| dmc | square 1 at 15, tone cancelled by DAC steps from X to vols[X] for X = 82 down to 0 | X→level: 0→23, 1→25, 2→26, 8→33, 16→43, 32→63, 48→83, 64→104, 82→127 (more steps in dmc.s): the DAC's curve flattens as the level rises |

These check the nonlinear mixing formulas and that the squares' output is separate from the triangle/noise/DMC one.

## 11. cpu_reset (2 ROMs)

| ROM, code | Check |
|---|---|
| registers 2 | power-on: A=X=Y=0, P=$34, S=$FD (CRC EAE4AAFA). Note AccuracyCoin's author found noise in these on some consoles |
| registers 3 | reset: I set, S down by 3, A, X, Y and the other flags kept (CRC 717C409F) |
| registers 4 | bytes $0110-$0112 unchanged: reset's three stack cycles don't write |
| ram_after_reset 3 | the 2 KB of RAM unchanged by reset |

## 12. AccuracyCoin (from its README; NTSC RP2A03G + RP2C02G)

147 tests; menu pages as numbered in the README. Codes are what a FAIL means. Below, "needs" = a code that only says that a needed test or behaviour is
missing. README facts are taken as the author's console results [M], comments in [ ] are mine.

### 12.1 APU registers and DMA (page 13)

| Test | Code | Requirement |
|---|---|---|
| DMA + Open Bus | 1 | LDA $4000 isn't $00 when no DMA occurs [it reads the bus, $40] |
| | 2 | a DMC DMA at the right cycle leaves its byte on the data bus for that open-bus read |
| DMA + $2002 Read | 1 | needs SLO abs,X |
| | 2 | the DMA's halt/dummy/alignment cycles read $2002 when the CPU is halted there [so the VBL flag is already gone at the CPU's own read] |
| DMA + $2007 Read | 1 | needs the PPU read buffer |
| | 2 | the idle DMA cycles read $2007 |
| | 3 | each moves the PPU's v register, the right number of times |
| DMA + $2007 Write | 1 | needs the previous test |
| | 2 | a write cycle delays the DMA |
| DMA + $4015 Read | 1 | the frame flag must be set at all |
| | 2 | the idle cycles read $4015, so they clear the frame IRQ flag before the CPU's read |
| DMA + $4016 Read | 1 | the idle cycles read $4016 and clock the controller |
| DMC DMA Bus Conflicts | 1 | DMA on the right CPU cycle |
| | 2 | when the CPU's address is in $4000-$401F, the DMC's read address also selects an APU register, and the two values meet on the bus |
| | 3 | such a conflict with $4015 clears the frame IRQ flag |
| | 4 | the controller port's open bus bits differ by console |
| DMC DMA + OAM DMA | 1 | DMC timing at rate $E |
| | 2 | total cycles of the overlapping DMAs [table in section 6 above gives the known costs] |
| Explicit DMA Abort | 1 | DMC timing at rate $E |
| | 2 | cycles spent when $4015 bit 4 is cleared close to the DMA |
| Implicit DMA Abort | 1 | DMC timing at rate $E |
| | 2 | cycles spent when a sample ends by itself close to a reload |
| | 3 | the 1-cycle DMA is not put off by a write cycle: if its cycle is a write, it doesn't happen |
| | 4 | timing when the sample loops |

Accepted variants ("success codes"):

| Test | 1 | 2 |
|---|---|---|
| DMA + $2002 Read; DMA Landing on Write | load DMA 2 APU cycles after the $4015 write (common) | 3 APU cycles (uncommon) |
| DMA + $4016 Read; Controller Clocking; DMC DMA Bus Conflicts | controller read as on a US NES / AV Famicom | as on a Famicom |
| APU Register Activation | controllers not clocked by the OAM DMA's bus conflict | clocked |
| Implicit DMA Abort | CPU from mid-1990 on | earlier CPU |

### 12.2 APU (page 14)

**APU Length Counter**

| Code | Requirement (pulse 1) |
|---|---|
| 1 | $4015 bit 0 is 0 before $4003 is written |
| 2 | 1 after |
| 3 | 0 when the length has run out |
| 4 | $4017=$80 clocks the length at once |
| 5 | $4017=$00 doesn't |
| 6 | disabling clears the length at once |
| 7 | a load while disabled is ignored |
| 8 | halted: not clocked |
| 9 | halted: the value stays as it was |

**APU Length Table**: 1 needs the test above. Codes 2-9, A-X: entries 0-31 in order; the values are those of section 1's table (2: 10, 3: 254, 4: 20, 5: 2, 6: 40, 7: 4, 8: 80, 9: 6, A: 160, B: 8,
C: 60, D: 10, E: 14, F: 12, G: 26, H: 14, I: 12, J: 16, K: 24, L: 18, M: 48, N: 20, O: 96, P: 22, Q: 192, R: 24, S: 72, T: 26, U: 16, V: 28, W: 32, X: 30).

**Frame Counter IRQ**

| Code | Requirement |
|---|---|
| 1 | flag set in 4-step mode with IRQ allowed |
| 2, 3, 4 | not set: 4-step inhibited; 5-step allowed; 5-step inhibited |
| 5 | reading $4015 clears it |
| 6 | the clear takes place when the APU goes from a put to a get |
| 7 | and not yet when it goes from a get to a put. [A read on a get followed by a read on the next cycle returns 1 twice] |
| 8 | going to 5-step mode with the flag set leaves it set |
| 9 | setting the inhibit bit clears it |
| A, B | too early / too late, $4017 written on a put |
| C, D | too early / too late, $4017 written on a get |
| E | read on the last cycle before the first set: flag set afterwards ("it gets set on the following 2 CPU cycles") |
| F | read on the first set cycle: flag still set afterwards |
| G | read one cycle later: still set afterwards |
| H | read one more cycle later: cleared |
| I | 29827 cycles after the counter's restart: not set |
| J | 29828: set, even with IRQ inhibited |
| K | 29829: set, even with IRQ inhibited |
| L | 29830: not set if inhibited |
| M | inhibited: those two cycles of flag cause no IRQ |
| N, O | the IRQ on the right CPU cycle (two checks, not told apart in the README) |

[With a put write the restart is at +3, so I-L are +29830 to +29833: the same numbers as apu_test 6. E, F, G, H are reads at +29830, +29831, +29832, +29833.
How it fits 6 and 7: a read at +29831 (get) clears at the end of +29832, and at +29832 (put) at the end of +29832; both come before the set at +29833. A read at +29833
clears at the end of +29834, after the last set.]

**Frame Counter 4-step / 5-step**: codes 1/2, 3/4, 5/6: first, second, third length clock early/late. [README has no numbers; use section 1's 5-len_timing.]

**Delta Modulation Channel**

| Code | Requirement |
|---|---|
| 1 | $4015 bit 4 is 1 while playing, 0 when the sample ends |
| 2 | restart reloads the length |
| 3 | $10 to $4015 after the end starts a new sample |
| 4 | $10 while playing does nothing |
| 5 | $00 stops at once |
| 6 | $4013 written while playing doesn't alter the current length |
| 7, 8 | IRQ flag not set when IRQ is off; set when on and the sample ends |
| 9 | reading $4015 doesn't clear it |
| A | writing $4015 does |
| B | turning IRQ off in $4010 does |
| C, D | a looping sample loops; and never sets the IRQ flag |
| E | loop bit cleared then set again: still loops |
| F | loop bit cleared: the sample plays its remaining bytes |
| G | each loop reloads the length from $4013 |
| H | $4013=$00: 1 byte |
| I | one-byte buffer, filled at once when empty |
| J | DMA on the right CPU cycle |
| K | the address goes from $FFFF to $8000 |
| L, M, N | $4015 written when the DMC timer has 2, 1, 0 cycles left before its clock: still no DMA before the write's own 3 or 4 cycle delay is over |

**APU Register Activation**

| Code | Requirement |
|---|---|
| 1 | needs CPU and PPU open bus, PPU read buffer, DMA + Open Bus, DMA + $2007 Read |
| 2 | no extra bits on the controller port |
| 3 | $4015 read clears the frame flag |
| 4 | OAM DMA from page $40 can't read APU registers while the CPU's own address is outside $4000-$401F [README says "if $40 is written to $4016"; $4014 is meant, I think] |
| 5 | something went wrong in the open-bus code run; perhaps port 2 clocked too often |
| 6 | with the CPU's address inside $4000-$401F, the OAM DMA does read the registers, and their mirrors (every 32 bytes of the page) |
| 7 | the bus conflicts that result |

**Controller Strobing**

| Code | Requirement |
|---|---|
| 1 | $02 to $4016 doesn't strobe |
| 2 | any value with bit 0 does |
| 3 | the strobe happens when the CPU goes from a get to a put |
| 4 | not when it goes from a put to a get [so a 1 that stands for one cycle only, as in a read-modify-write on $4016, strobes or not by phase] |

**Controller Clocking**

| Code | Requirement |
|---|---|
| 1 | after 8 reads bit 0 is always 1 |
| 2 | reads while strobed don't shift; the register keeps loading |
| 3 | needs SLO abs,X |
| 4 | NES/AV Famicom: two reads on successive cycles clock once |
| 5 | same: both give the same value |
| 6 | same: a DMC DMA on the $4016 read clocks it by the idle cycles, and the LDA after the DMA's get clocks it again |
| 7 | same: if the DMA's get itself conflicts with $4016, there's one clock only in the whole LDA |

### 12.3 CPU behaviour 2 (page 15): the DMA-related ones

**DMA Landing on Write**

| Code | Requirement |
|---|---|
| 1 | open bus isn't always 0 |
| 2 | needs the DMC DMA's byte on the bus, on time |
| 3 | PPU registers mirrored at $2008-$3FFF |
| 4 | a DMC DMA can't start on a write cycle; it waits for the next read |
| 5 | if [so delayed] it begins on a get it is 1 cycle shorter [3 instead of 4] |
| 6 | two writes in a row: 2 cycles late, then the usual 4 |
| 7 | $4015 written on a get: load DMA after 4 CPU cycles |
| 8 | on a put: after 3 |
| 9 | load DMAs can't halt on write cycles either |
| A | a load DMA delayed by 1 lasts 4 cycles |

**DMC Reload Timing**: 1: $4010 written as the DMC timer reloads: that reload uses the new rate.

**DMC Playback Rate**: 1: DMA updates the bus. Cycles between DMAs (8 bits), codes 2-H for rates 0-F: 3424, 3040, 2720, 2560, 2288, 2032, 1808, 1712, 1520, 1280, 1136, 1024, 848, 672, 576, 432.

**Internal Data Bus**

| Code | Requirement |
|---|---|
| 1 | open bus right across a page crossing; DMC DMA timing right |
| 2 | a DMC DMA conflict with $4015 can't change the internal data bus |
| 3 | $4015 reads show on the internal data bus only, never the external one |

[2 and 3 read together: the README doesn't say more. $4015's value reaches the CPU, but what stays on the external bus is what was there before.]

**Instruction Timing**: 1 DMA updates the bus; 2 DMC timing at rate $E; then cycle counts:

| Code | Instructions | Cycles |
|---|---|---|
| 3, 4, 5, 6 | JSR, RTS, BRK, RTI | 6, 6, 7, 6 |
| 7, 9 | PHP (printed twice; one must be PHA) | 3 |
| 8, A | PLA, PLP | 4 |
| B, C | JMP, JMP (ind) | 3, 5 |
| D, P | immediate; implied | 2 |
| E, F | zero page; its read-modify-write | 3, 5 |
| G, H | zp,X/Y; RMW | 4, 6 |
| I, J | absolute; RMW | 4, 6 |
| K | STA abs,X/Y | 5 always |
| L | other abs,X/Y | 4, or 5 when a page is crossed |
| M | RMW abs,X | 7 always |
| N | (zp,X) | 6 |
| O | (zp),Y | 5, or 6 crossed |
| Q, R, S | branch not taken, taken, taken + page crossed | 2, 3, 4 |

**Implied Dummy Reads**: 0 needs SLO abs,X; 1 no extra controller bits; 2 needs the frame IRQ flag; 3 needs the DMA's bus update; 4 needs open bus (a crash here: JSR's cycles are in the wrong order).
5-X: cycle 2 reads the byte after the opcode (PC already incremented) for, in order: ASL A, CLC, LSR A, CLI, DEY, TXA, TYA, TXS, INY, DEX, CLD, ROL A, SEC, ROR A, SEI, TAY, TAX, CLV, TSX, INX, SED, NOP, PHP, PHA, PLP, PLA, BRK,
RTI, RTS. Y: RTS reads once more on cycle 6.

**Branch Dummy Reads**: 1-3 need RAM mirrors, PPU open bus, $2004 reads. 4: a taken branch's 3rd cycle reads the byte after the operand. 5: its 4th cycle (page crossed) reads from the target with the old high byte.

**JSR Edge Cases**: 1 return address value; 2 pushed between reading operand byte 1 and 2; 3 needs open bus; 4 the second operand byte is left on the data bus.

### 12.4 CPU interrupts (page 12)

**Interrupt Flag Latency**

| Code | Requirement |
|---|---|
| 1 | DMC sample end + DMC IRQ on + I clear: IRQ |
| 2 | after CLI, the IRQ comes 2 instructions on (CLI polls before its cycle 2) |
| 3 | an IRQ can come right after SEI's last cycle (same reason) |
| 4 | then I is set in the pushed flags |
| 5 | IRQ again after RTI if not acknowledged and the pulled I is clear |
| 6 | and right after RTI's last cycle (I is pulled before its poll) |
| 7 | PLP: as CLI, 2 instructions |
| 8 | the DMA raises the IRQ on the right CPU cycle |
| 9, A, B | branches poll before cycle 2, not before cycle 3, and before cycle 4 |
| C, D | E can't be judged without PPU open bus / CPU open bus |
| E | an IRQ seen at a branch's first poll, gone by the second, still occurs |

**NMI Overlap BRK**: 1 BRK returned to a wrong address; 2 NMI time or hijacking wrong. **NMI Overlap IRQ**: 1 NMI time, IRQ time or hijacking wrong.

### 12.5 CPU behaviour (page 1)

| Test | Codes |
|---|---|
| ROM is not Writable | 1 writes don't change ROM |
| RAM Mirroring | 1 reads, 2 writes of $0800-$1FFF reach $0000-$07FF |
| PC Wraparound | 1 opcode at $FFFF takes its operands from $0000, $0001 |
| The Decimal Flag | 1 no effect on ADC/SBC; 2 still pushed by PHP/BRK |
| The B Flag | 1 PHP sets it; 2 BRK sets it; 3 an IRQ must have occurred; 4 IRQ, 5 NMI push it clear; 6-9 bit 5 pushed set by PHP, BRK, IRQ, NMI |
| Dummy read cycles | 1 LDA $20F2,X with X=$10 reads $2002's mirror twice; 2 no dummy read without a page crossing; 3 its address; 4, 5 STA abs,X has one, and its address; 6, 7 LDA (zp),Y only when crossing; 8 STA (zp),Y none without crossing [as the README has it; on the 6502 STA (zp),Y does read before writing, so take this code as what the README says, not as fact]; 9 with crossing; A, B none for (zp,X) |
| Dummy write cycles | 1 PPU open bus exists; 2 RMW writes $2006 twice; 3 also with X |
| All NOP Instructions | 1-S: $04 0C 14 1A 1C 34 3A 3C 44 54 5A 5C 64 74 7A 7C 80 82 89 C2 D4 DA DC E2 EA F4 FA FC, in this order |

**Open Bus**

| Code | Requirement |
|---|---|
| 1 | not all zeroes |
| 2 | LDA abs from open bus gives the address's high byte |
| 3 | a page crossing by indexing doesn't put the corrected high byte on the data bus |
| 4 | running code from open bus takes opcodes from the last bus value; writes update the bus |
| 5 | dummy reads update it |
| 6 | the top 3 bits of a controller read are open bus |
| 7 | reading $4015 doesn't update it |
| 8 | every write does, also to $4015 |
| 9 | $4015 bit 5 is open bus |

### 12.6 Other tests that lean on DMA timing

- Unofficial SHA, SHX, SHY, SHS (pages 3-11), codes 7-C: RDY going low 2 cycles before the write cycle changes the instruction's result (target address, A, X, Y, flags, S). A DMC DMA halt there must be visible to
  the CPU core: [the "AND with high byte + 1" part drops out; the README only says the result differs].
- INC $4014 (page 20): 1 DMA updates the bus; 2 the OAM DMA uses the page of the **second** write; 3 one DMA only, not two. [First haltable cycle is after both writes.]
- Misaligned OAM DMA (page 19): 2 OAM DMA starts writing at the current OAM address.
- Four tests (the three overlap/abort tests and Instruction Timing) list "DMC timing at sample rate %1110" (576 cycles between DMAs) as a first check, so that rate must be exact for the rest to mean anything.
- Power-on (page 16, DRAW only): A, X, Y = 00, S = FD, flags 04 on the author's console; noise is known on others.

## 13. Numbers in one place (short-delay $4017 write at +0; for a write on a get add 1)

| Event | NTSC | PAL |
|---|---|---|
| Frame counter in its first state (the 5-step mode's immediate clock acts at +2; no ROM tests that cycle) | +3 | +3 [I: not tested apart] |
| 1st length clock collides with a $4000/$4003 write at | +14915 | +16629 |
| its result readable from | +14916 | +16630 |
| 2nd, 4-step: readable from | +29832 | +33256 |
| 3rd, 4-step | +44746 | +49884 |
| 2nd, 5-step | +37284 | +41568 |
| 3rd, 5-step | +52198 | +58196 |
| IRQ flag set on | +29831, 29832, 29833 | +33255, 33256, 33257 |
| /IRQ first sampled low, end of | +29831 | +33255 |
| earliest interrupt sequence, cycle 1 | +29833 | +33257 |
| 4-step period | 29830 | 33254 |
| 5-step period | 37282 | 41566 |
| Program's first cycle after power-on's implied $4017=$00 | +9 to +12 | not tested |
| OAM DMA, write on get / put | 513 / 514 | not tested here |
| Reload DMA alone | 4; 3 if delayed by an odd number of writes | - |
| DMC inside OAM DMA; on its second-to-last put; on its last put | 2; 1; 3 | - |
| Load DMA after $4015 written on put / get | halts at +3 / +4 | - |

Quarter-frame-only steps (envelope, linear counter) have no direct cycle test in any of these ROMs.

## 14. Open questions

1. Exact cycle of the envelope/linear-only clocks. Experiment: the triangle's linear counter isn't readable, so record audio or use the $4018-$401A test registers on a 2A03G with pin 30 high.
2. PAL: OAM and DMC DMA lengths and the $4015 write delay have no ROM in these sets. Experiment: sprdma_and_dmc_dma's method with PAL DMC rates.
3. dmc_dma_during_read4's two accepted outputs depend on the CPU/PPU alignment; which alignment gives which isn't stated. Experiment: print the alignment (sync_vbl plus a $2002 race test) beside the result.
4. AccuracyCoin's README gives no cycle numbers for Explicit and Implicit DMA Abort, DMC DMA + OAM DMA, or the 4- and 5-step tests. Pass or fail of the ROM is the only check; expected figures come from dma.md and section 6.
5. dmc_tests has no published reference; compare with a recording of a console.
6. "Dummy read cycles" code 8 as printed in the README contradicts the usual 6502 rule for STA (zp),Y. The ROM's behaviour decides; don't build on the sentence.
