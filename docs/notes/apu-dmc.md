# DMC channel (2A03 / 2A07)

Written Dec 22, 2026. DMA cycle tables are in `dma.md`; this file covers everything else in the channel.

## How to read this

Phases and half cycles used in both files:

| Term | Meaning |
|---|---|
| get / put | The two CPU cycles of one APU cycle. DMA can read memory only on a get and OAM DMA writes only on a put (NESdev "DMA"). Which one the CPU starts on after power or reset is random (measured: "DMA", "User:Fiskbit"). |
| phi1 / phi2 | First and second half of one CPU cycle. A CPU write reaches an APU register in phi2 of its cycle. |
| ACLK1 | Die clock, active in phi1 of a **get** cycle (Breaking NES clkgen + dma/dpcm diagrams: the OAM read slot is the one opened by ACLK1). |
| ACLK2 | Die clock, active in phi1 of a **put** cycle. |

So internal APU events happen at the *start* of a cycle and a CPU write lands at its *end*. When both are in the same cycle number, the
internal event is first and does not see the write.

Tags: **[M]** measured on hardware (wiki or test ROM validated on a console). **[C]** read off the die circuit (Breaking NES `dpcm.md`,
`dma.md`, and a half-cycle model of those diagrams run for these notes). **[I]** inferred by me from the others. Facts with [M] and [C] agree.

## Registers

| Register | Bits | Meaning | Source |
|---|---|---|---|
| $4010 W | `IL--RRRR` | I = IRQ enable, L = loop, R = rate index | APU DMC |
| $4011 W | `-DDDDDDD` | Direct load of the 7-bit level, takes effect in the write cycle | APU DMC |
| $4012 W | `AAAAAAAA` | Sample address = $C000 + A*64 | APU DMC |
| $4013 W | `LLLLLLLL` | Sample length = L*16 + 1 bytes | APU DMC |
| $4015 W bit 4 | | Enable / disable. ANY write to $4015 also clears the DMC IRQ flag | APU DMC |
| $4015 R bit 4 | | 1 while the sample is active (bytes remaining > 0) | APU DMC |
| $4015 R bit 7 | | DMC IRQ flag. Reading does NOT clear it | APU DMC; apu_test 7 #10 |
| $401A R | `-DDDDDDD` | Current level, only when the test pin is high (2A03 only) | Breaking NES regs.md |

On the die, bit 4 of $4015 is its own flip-flop, not a comparison of the byte counter with 0. It is set or cleared by the write, and cleared by
the end of a non-looping sample. An explicit stop does not zero the byte counter; it only drops the flip-flop. Since a restart always reloads the counter,
software sees the documented "counter = 0" behaviour. [C]

## Timer (rate)

Period in CPU cycles between output-unit clocks (all even; half of each is the count of APU cycles). [M: APU DMC; C: NTSC column recomputed from
the die's 9-bit LFSR and decoder table, all 16 match]

| Index | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | A | B | C | D | E | F |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| NTSC 2A03 | 428 | 380 | 340 | 320 | 286 | 254 | 226 | 214 | 190 | 160 | 142 | 128 | 106 | 84 | 72 | 54 |
| PAL 2A07 | 398 | 354 | 316 | 298 | 276 | 236 | 210 | 198 | 176 | 148 | 132 | 118 | 98 | 78 | 66 | 50 |

- PAL indexes 4 and C look mistuned but are the real chip's values (verified on a PAL NES: Talk:APU DMC, 2012).
- Dendy-timing clones use the NTSC table (APU DMC). "Some clones use the NTSC DMC table even when built for PAL" (CPU variants).
- One byte lasts 8 periods: 3424, 3040, 2720, 2560, 2288, 2032, 1808, 1712, 1520, 1280, 1136, 1024, 848, 672, 576, 432 CPU cycles on NTSC.
  These are the DMA-to-DMA distances AccuracyCoin "DMC Playback Rate" checks (codes 2 to H).

Behaviour of the timer:

| Fact | Tag |
|---|---|
| It is free-running. It never stops, not when the channel is disabled, silent, or when the CPU is halted by DMA. | C; M (blargg, forum t6100: bit counter runs with no sample) |
| It advances once per APU cycle, on ACLK2, so an output clock always falls at the start of a **put** cycle. | C |
| The rate is read only at the moment the timer reloads. A $4010 write does not restart or shorten the period in progress. | C; M (blargg, t6100: after changing the rate from F to 0 "the first bit lasts 54 cycles and each remaining bit 428") |
| The reload happens in phi1 of the put. So a $4010 write in the get just before that put (or earlier) sets the period that starts there; a write in that same put cycle misses it and takes effect one period later. | C |
| Nothing but reset touches the timer's phase: not $4015, not $4010, not a restart. | C |

AccuracyCoin "DMC Reload Timing" code 1: "Writing to $4010 as the DMC timer resets should cause the timer to reload using the new value." By the circuit this is the
write in the get right before the reload put. The README does not say which cycle it hits. See open question 1.

## Output unit

State: 8-bit shift register, 3-bit bit counter (counts all 8 values and wraps), a silence flag, the 7-bit level.
Each timer clock (start of a put, call it E) does all of this at once, using values as they stood at the start of the preceding get (E-1): [C]

| # | Action |
|---|---|
| 1 | If not silent: shift-register bit 0 = 1 and level <= 125: level += 2. Bit 0 = 0 and level >= 2: level -= 2. Otherwise the level is unchanged. |
| 2 | Bit counter + 1. |
| 3 | If this was not the 8th clock of the byte: shift right by one. |
| 4 | If this was the 8th clock and the sample buffer is full: copy buffer to shift register, mark buffer **empty**, silence off. |
| 5 | If this was the 8th clock and the sample buffer is empty: silence on. The shift register is left alone. Checked again 8 clocks later. |

- "Full" in steps 4 and 5 means full at the start of the get before the clock (E-1 phi1). A byte fetched by a DMA get in E-1 itself is too late on early 2A03s and just in time on late ones:
  see "Byte arriving at the last moment" in `dma.md`. A byte fetched in E-3 or earlier is always in time; one fetched in E+1 or later never is. [C; M for the two edge cases]
- Bits are used least significant first (Errata; APU DMC).
- On the 8th clock step 1 still uses the old byte's last bit and the old silence flag; the new byte's first bit changes the level one full period later. [C]
- The 8-clock frame is free-running too. Starting a sample does not align it. The first byte waits for the current frame's end: 0 to 8 periods. [M: APU DMC "up to 8 timer clocks"; C]
- Limits: the level's upper six bits are an up/down counter that will not pass 63 or go below 0. Bit 0 is separate storage that only $4011 writes change. So an odd level stays odd:
  range 1..127 if odd, 0..126 if even. [C] The wiki's "level < 126 adds, level > 1 subtracts" gives the same results.

### $4011 write against a timer clock

The wiki says only that a $4011 write "can be ignored" if the output unit clocks at the same time. The circuit says how: [C]
the counter's next value is prepared at the start of the get before the clock (E-1 phi1) from the level at that moment, then loaded at E phi1.

| $4011 write in cycle | Result |
|---|---|
| E-2 (put) or earlier | Normal: written value, then +-2 at E |
| E-1 (get), and the clock at E changes the level | **Write lost in bits 1-6**: level becomes (old level +-2) in bits 1-6; bit 0 is the *written* bit 0 |
| E-1 (get), and the clock at E does not change the level (silent, or old level at its limit) | Written value stays |
| E (put) or later | Written value stays (it lands after the step) |

Whether the limit test uses the old value: yes, it is latched at the same time as the prepared value. [C]

## Sample buffer and reader

- The buffer holds one byte plus a full/empty flag. It is filled only by a DMC DMA and emptied only by step 4 above (or reset). [M/C]
- Disabling does not empty it: a byte already in the buffer is still played. (`dmc_tests/buffer_retained`; C)
- A DMA is wanted whenever the reader is enabled (delayed enable, below) AND the buffer is empty. It is checked every CPU cycle, in phi2. [C]
  - reader enabled while the buffer is empty = "load DMA" (first wanted on a **get**);
  - buffer emptied while the reader is enabled = "reload DMA" (first wanted on the **put** E, the very cycle of the timer clock).
- If the enable arrives while the buffer is still full, no load DMA happens. The next DMA is an ordinary reload when the buffer empties. [C/I]
- The byte is taken from the CPU's **internal** data bus in phi2 of the DMA's get cycle. [C]
- Address: 15-bit up counter, A15 wired to 1, so $FFFF is followed by $8000. [C; M: AccuracyCoin DMC code K; Talk:APU DMC 2011]

### End of byte ("sample end" check)

After a DMC get in cycle G the counter is handled at the start of the next put, **G+1**: [M for the 2A03, see "reconciling" below]

| Bytes left before this fetch | Loop | What happens at G+1, phi1 |
|---|---|---|
| 2 or more | any | address + 1, bytes remaining - 1 |
| 1 (last byte) | 1 | address and length reloaded from the **current** $4012/$4013. Stays active. No IRQ |
| 1 (last byte) | 0 | address and length reloaded as well (invisible), $4015 bit 4 := 0, and if IRQ enable is 1 the IRQ flag := 1 |

- G+1 is the CPU's first un-halted cycle after the DMA (unless OAM DMA goes on). A $4015 read in that very cycle already sees bit 4 = 0 and bit 7 = 1. [I]
  Supported by apu_test 7 #19: `STA $4015 / LDA $4015` with a 1-byte sample must read bit 4 = 0, bit 7 = 1; when the $4015 write is on a get, the load DMA halts that LDA's own
  $4015 read, so the read that completes is at G+1.
- The loop and IRQ enable bits are looked at only then. So clearing L mid-sample ends the sample at the end of the present pass; clearing and setting it again before the end has no effect. [M: apu_test 7 #15, #16; AccuracyCoin DMC E, F]
- $4012/$4013 are copied only at a start or a loop. [M: apu_test 7 #7, #17; AccuracyCoin DMC 6, G]
- The "8 bits played" and "sample ended" events are unrelated: bit 4 clears when the last byte is *fetched*, up to 16 output clocks before it has finished playing. [M: wiki; C]

### Chip differences for the end of the sample

| Chip | bit 4 clears | Source |
|---|---|---|
| Official 2A03 | G+1 | "DMA" example tables, "CPU variants" |
| UA6527P, T1818P, UM6561xx-2 F/AF, TA-03NP1 | one APU cycle later, G+3 (DMC IRQ suspected to be late by the same amount) | "CPU variants", "DMA" |
| 2A07 | not known | "DMA" |

**Reconciling with Breaking NES.** Traced literally, that wiki's sample-buffer diagram gives G+3 (the "PCM done" flip-flop is set in phi2 of G and only sampled at the
next ACLK1). That is the clone behaviour, not what the NESdev wiki measured on Nintendo chips. The measured tables need G+1. **Use G+1 for a 2A03.** Everything else in the diagram fits the measurements.

## Writing $4015 bit 4

### Delay chain [C; matches M]

1. The write changes bit 4 in phi2 of write cycle W. A $4015 read afterwards shows it at once.
2. At the start of every get cycle g the circuit samples bit 4.
3. **Counter load**: if the sample at g is 1 and the one at g-2 was 0, address and length are loaded from $4012/$4013 at the start of put g+1.
4. **Reader enable** in get g and the put after it = the sample taken at g-2.

| Write cycle W | Sampled | Counters loaded | Reader enable changes | Load DMA first tries to halt |
|---|---|---|---|---|
| **put** | W+1 | W+2 (put) | W+3 (get) | **W+3** (3rd cycle after the write) |
| **get** | W+2 | W+3 (put) | W+4 (get) | **W+4** (4th cycle after the write) |

Measured statement: "load DMAs are scheduled to halt on a get cycle during the 2nd APU cycle after the write (3rd or 4th CPU cycle)" ("DMA"). AccuracyCoin "DMA Landing on Write": code 7 = write on get, load after 4 cycles; code 8 = write on put, after 3.

The delay holds even if the timer clocks meanwhile: a DMA never starts before W+3/W+4 (AccuracyCoin DMC codes L, M, N: timer 2, 1 or 0 cycles from its clock).

AccuracyCoin also accepts, as "the uncommon behavior", a load DMA one APU cycle later (3 APU cycles after the write instead of 2) as success code 2 of "DMA + $2002 Read" and "DMA Landing on Write". The wiki does not
mention it and no source says which consoles do it. The common behaviour is the one in the table. See open question 3.

### Enabling (bit 4 = 1)

- While bit 4 is already 1: no effect on playback (no reload, no DMA), but the IRQ flag is cleared. [M: apu_test 7 #5]
- After a natural end or a stop: counters reload and playback starts as in the table. [M: apu_test 7 #3, #4]
- Write in cycle G+1 of the last byte (same cycle as the natural end): the end happens in phi1, the write in phi2. Bit 4 ends as 1 and the IRQ flag as 0. The end has
  already reloaded the counters and the sampler never saw a 0, so the new pass starts with no enable delay. [C]
- Write before G+1: ignored as "already active", then the sample ends. [C]

### Disabling (bit 4 = 0)

- $4015 bit 4 reads 0 at once. [M: apu_test 7 #6]
- The byte in the buffer and the bits in the shift register still play. [M/C]
- No new DMA can start from cycle W+3 (write on put) or W+4 (write on get). Up to then one still can. What happens to one that starts right at the edge is the
  "aborted DMA" of `dma.md`: 1 cycle, no fetch.
- A DMA that got past that edge completes. Its byte goes into the buffer and will be played, and the end-of-byte step still runs. If it was the *last* byte (bytes left = 1, no loop, IRQ enabled), the IRQ flag is set at G+1 even though the
  program has just written $00. [C, not measured]

### Two writes in consecutive cycles (read-modify-write on $4015) [C]

Bit 4 is only looked at once per APU cycle, at the start of a get.

| Pulse | First write on put | First write on get |
|---|---|---|
| 1 -> 0 -> 1 | the 0 is seen: sample restarts from the beginning | the 0 is not seen: playback goes on undisturbed |
| 0 -> 1 -> 0 | the 1 is seen: one load DMA (3 cycles) happens | nothing happens |

## IRQ flag

| Event | Effect | Time |
|---|---|---|
| Last byte fetched, L = 0, I = 1 | set | start of G+1 |
| Any $4015 write | cleared | phi2 of the write |
| $4010 write with I = 0 | cleared, and held at 0 as long as I = 0 | phi2 of the write |
| $4010 write with I = 1 | no change (does not bring a cleared flag back) | |
| $4015 read | no change | |
| Reset | cleared | |

Sources: APU DMC, apu_ref.txt, apu_test 7 #8 to #14, AccuracyCoin DMC 7 to D; the "held" part [C].
- The CPU's IRQ line is low as long as the flag is set (level, not edge), ORed with the frame counter's.
- The line falls at the start of G+1, so the CPU's detector, which samples in phi2, sees it in cycle G+1: the first cycle in which the CPU runs again. If that is
  the instruction's polling cycle, the IRQ is taken after that instruction. [I] AccuracyCoin "Interrupt Flag Latency" code 8 checks this ("The DMA triggered an IRQ on the wrong CPU cycle").

## Power-on and reset

| Item | Power-on | Reset | Source |
|---|---|---|---|
| $4010 (I, L, rate) | 0 | unchanged | CPU power up state [M]; no reset input on the die [C] |
| $4012, $4013 | 0 | unchanged | same |
| Level ($4011) | 0 | level AND 1 | same [M]; upper 6 bits have a clear, bit 0 has none [C] |
| $4015 bit 4, IRQ flag | 0 | 0 | same |
| Sample buffer | empty | empty | [C] |
| Shift register, bit counter | 0 | 0 | [C] |
| Silence flag | silent | silent | [C] |
| Address / byte counters | cleared (address $8000) | cleared | [C]; invisible, a start reloads them |
| Timer LFSR | "0?" | "?" | CPU power up state, uncertain. [C]: reset shifts zeros in, so it holds 0 |

If the LFSR starts at 0, the first period is **1024 CPU cycles** (512 APU cycles, the timer clocks on the 512th put), then the $4010 rate. [C]
A boot-time model can also randomise it: forum posts report the DMC's phase differing between power-ups (Dwedit, t9009, observation on one game, not a measurement).

## What the tests need (short)

- apu_test 8 / AccuracyCoin rates: period table.
- apu_test 7, AccuracyCoin "Delta Modulation Channel": all rules above, code I = buffer refilled at once when empty; code 5 = $00 stops at once.
- blargg's `sync_dmc` (used by dmc_dma_during_read4, apu_test 8): starts a 1-byte sample *twice* ($10, NOP, $10 to $4015): the first fetch fills the empty buffer and
  ends; the second start finds the buffer full, so its DMA waits for the buffer to empty, which reveals the timer. Its loop is 3421 + 4 cycles, against the byte time of 3424. The code comment says "DO NOT write to memory. It affects timing".

## Open questions

1. **Exact window of the $4010 write at a reload.** Circuit: get before the put is in time, the put itself is too late. Not measured in anything I could read. Test: AccuracyCoin "DMC Reload Timing"; or own ROM: sync to the DMC, change rate F to 0 at each of 4 consecutive offsets, time the next DMA.
2. **$4011 lost write**: only "can be ignored" is documented. Bit 0 surviving and the exact cycle are from the circuit. Test: sweep a $4011 write over a playing $FF or $00 sample at single-cycle steps on a console with the test pin high, or record audio.
3. **Load DMA after 3 APU cycles** (AccuracyCoin's uncommon behaviour): which chips, or which power-up condition. Test: success code of "DMA Landing on Write" by console revision.
4. **2A07**: when the sample ends (G+1 or G+3), and whether its load delay is the same. Test: apu_test 7 #19 with the $4015 write on each phase, on a PAL console.
5. **Timer LFSR at reset**: wiki has "?". Test: time from reset to the first DMC DMA with rate F, buffer full.
6. **IRQ set by a DMA in flight after $00 was written.** Circuit only. Test: 1-byte-left sample, I = 1, write $00 one cycle before the reload DMA (E-1), read $4015 bit 7 later.

## Sources used

NESdev Wiki: APU DMC (stored copy of Dec 20, 2026), Talk:APU DMC, DMA, CPU power up state, CPU variants, 2A03, Errata, User:Fiskbit; nesdev.org/apu_ref.txt. Forum archive: t6100, t7547, t8751, t8978, t8872, t9009, t14091, t14120.
Breaking NES: dpcm.md, dma.md, clkgen.md, regs.md, core.md and their diagrams. Test sources: apu_test 7 and 8, dmc_dma_during_read4 (common/sync_dmc.s, common.inc). AccuracyCoin README. Not reachable: forum t23543, t25574, p40684, t1955.
