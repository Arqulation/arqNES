# APU channels: length counters, envelope, sweep, linear counter, timers, $4015, test registers

(DMC: see apu-dmc.md. Half and quarter pulse cycles: see apu-frame-counter.md, whose section 1 defines get/put, phi1/phi2 and the source short names.)

More short names: **[Len], [Env], [Swp], [Pul], [Tri], [Noi] wiki** = NESdev Wiki pages APU Length Counter, Envelope, Sweep, Pulse, Triangle, Noise (as fetched 20-22 Dec 2026).
**[Die]** = Breaking NES wiki pages on the 2A03 length counters, square, triangle, noise, registers, core, pads, with their logic diagrams.

## 0. The rule behind every same-cycle case

For everything clocked by the frame counter or by a divide-by-two timer (die):

1. phi1 of a **get** cycle G: the unit captures its decision (is it zero? is a reload pending? what is the decremented value?).
2. phi2 of G: a CPU write may change registers or load the counter.
3. phi1 of the **put** cycle P = G+1: the pulse acts on the captured decision. Values that come straight from a register (reload values, loop bit) are read live at this moment.
4. phi2 of P: a CPU write lands after the clock.

So a write in P or later is after the clock; a write in the cycle before G (a put) or earlier is before it; a write **in G** is the special case, given per unit below.

Register writes change the register itself in phi2 of the write cycle, get or put. There is no phase delay on registers, except: $4017's reset (frame counter), $4015's disable (section 3), the DMC, and OUT0-2 (controllers).

## 1. Write register map

| Addr | Bits | Meaning |
|---|---|---|
| $4000 / $4004 / $400C | 7-6 | duty (pulse only; unused on noise) |
| | 5 | length halt, and envelope loop |
| | 4 | constant volume |
| | 3-0 | volume, or envelope divider reload |
| $4001 / $4005 | 7 | sweep enable |
| | 6-4 | sweep divider reload P |
| | 3 | negate |
| | 2-0 | shift |
| | | side effect: sweep reload flag set |
| $4002 / $4006 | 7-0 | pulse period low |
| $4003 / $4007 | 7-3 | length index; 2-0 period high. Side effects: length load (if enabled), envelope restart, duty sequencer to its start. The pulse timer itself is **not** reloaded |
| $4008 | 7 | length halt, and linear counter control; 6-0 linear counter reload value |
| $4009, $400D | | no function |
| $400A | 7-0 | triangle period low |
| $400B | 7-3 | length index; 2-0 period high. Side effects: length load (if enabled), linear counter reload flag set. Neither the triangle's sequencer nor its timer is reset |
| $400E | 7 | noise mode; 3-0 period index |
| $400F | 7-3 | length index. Side effects: length load (if enabled), envelope restart |
| $4015 | 4-0 | enable DMC, noise, triangle, pulse 2, pulse 1 |

Register select: the APU block responds when address bits 15-5 of the **6502 core's own address** are $4000-$401F and picks the register with bits 4-0 of the **address on the 2A03's pins** (they differ only during DMA). [Die regs page], [Fiskbit]
$4000-$4014 and $4018-$401F read as open bus (section 8 and 10).

## 2. Length counters (pulse 1, pulse 2, triangle, noise: identical circuits)

### Table (index = written value >> 3)

| | +0 | +1 | +2 | +3 | +4 | +5 | +6 | +7 |
|---|---|---|---|---|---|---|---|---|
| $00 | 10 | 254 | 20 | 2 | 40 | 4 | 80 | 6 |
| $08 | 160 | 8 | 60 | 10 | 14 | 12 | 26 | 14 |
| $10 | 12 | 16 | 24 | 18 | 48 | 20 | 96 | 22 |
| $18 | 192 | 24 | 72 | 26 | 16 | 28 | 32 | 30 |

[Len wiki]; measured by blargg's len_table and [AC APU Length Table]. The die's decoder holds each value minus 1 (index 0 -> 9): the silicon goes silent on the clock that finds the
counter at 0. Counting from the table value and going silent on reaching 0 is the same thing. [Len wiki] says so too.

### Normal behaviour
- Half pulse: if not halted and nonzero, decrement. On reaching 0 the channel is silent and its $4015 bit reads 0. Halted: unchanged. [AC 8, 9], measured.
- Load register write: loads if the channel's enable is on; ignored if off (measured, [2005 01 code 7]).
- Enable off: length becomes 0 and can't be loaded. Enable on: no change by itself; the old value is lost for good. (measured, [2005 01 code 6], [apu_test 1 codes 6, 7])

### Same-cycle cases (P = put cycle where the half pulse acts, G = P-1)

| Write in | Halt bit written | Length loaded, counter was nonzero | Length loaded, counter was 0 |
|---|---|---|---|
| G-1 (put) or earlier | new halt value governs this clock | load, then decremented at P | load, then decremented at P |
| **G** (get) | **old** halt value governs this clock | **load lost**; old value is decremented at P | load kept, **not** decremented |
| P (put) or later | old halt value governed; new one from the next clock | old value decremented at P, then load | load kept |

Measured on NTSC [2005 10, 11] and PAL [pal 10, 11]: with half pulse at W+14916 (PAL W+16630), G = W+14915 (16629). They tested pulse 1 only; the four circuits are the same (die).

Further consequences from the die, **not measured**:
- Load in G with halt on and counter nonzero: the load is still lost (the pulse rewrites the captured old value even when it isn't decremented).
- Load in G with counter = 1 and not halted: the length still expires at P, so the channel is silent although it was just loaded.
- The immediate half pulse of a $4017 write with bit 7 follows the same table, with P = W+2 or W+3.

## 3. $4015 write (length part)

| Write lands on | Lengths of the channels written 0 become 0 at |
|---|---|
| put W | phi1 of W+2 |
| get W | phi1 of W+3 |

- (die; the delay can't be seen by a normal read, whose earliest $4015 read after STA $4015 is at W+4.) As long as the enable stays 0 the clear repeats every put cycle.
- Enabling is effective for any load written after it, even in the next cycle. (die)
- A load while disabled makes the $4015 bit read 1 until the next put cycle's phi1 (1 or 2 cycles). (die; practically unobservable)
- It also clears the DMC IRQ flag and starts/stops the DMC (apu-dmc.md). It has no effect on the frame IRQ flag.

## 4. $4015 read

| Bit | Content | Timing |
|---|---|---|
| 7 | DMC IRQ flag; not cleared by the read | see apu-dmc.md |
| 6 | frame IRQ flag; **cleared by the read** | copy refreshed only on get cycles: frame counter notes 5.3-5.4 |
| 5 | not driven: open bus | see below |
| 4 | DMC active (bytes remaining > 0) | see apu-dmc.md |
| 3-0 | noise, triangle, pulse 2, pulse 1 length nonzero | live value in phi2 of the read, so a clock or clear in phi1 of the same cycle is seen |

Buses ([APU wiki], [Die core, pads], [Fiskbit]):
- The 2A03 has an internal data bus (core, APU registers) and the external one (pins). Normally they're joined. During a $4015 read the pins are cut off: the data pads are in the high-impedance state in both directions.
- The value goes to the core over the internal bus only. Bit 5 is what the internal bus last held: **the last bus value from a cycle that wasn't a $4015 read**.
- External open bus is **unchanged** by the read: a following open-bus read returns the value from before the $4015 read, not the $4015 value. Measured by [AC Open Bus 7, 9], [AC Internal Data Bus 2, 3].
- Whatever drives the external bus during the read (a cartridge during a DMA whose address low bits select $15) is not seen by the core.
- *Writes* to $4015 (and all APU registers) do go out on the external bus and set open bus. Measured by [AC Open Bus 8].
- For LDA $4015 absolute, bit 5 is bit 5 of $40, i.e. 0.
- A repeated read by a halted CPU has the full side effect each cycle (clears bit 6's flag). Measured by [AC DMA + $4015 Read 2]. See dma.md.

## 5. Envelope (pulse 1, pulse 2, noise)

State: restart flag, divider (4 bits), decay level (4 bits). On each quarter pulse [Env wiki], [Die]:

| Restart flag | Divider | Action |
|---|---|---|
| set | any | flag cleared; decay = 15; divider = V |
| clear | nonzero | divider - 1 |
| clear | 0 | divider = V; if decay > 0: decay - 1; else if loop: decay = 15; else stays 0 |

- Divider period is V+1 quarter pulses. Decay runs also when constant volume is on.
- Output volume: V if constant volume, else decay. Selection is immediate (live) on a $4000/$4004/$400C write. (die)
- Restart flag set by writing $4003/$4007/$400F, in phi2, **whether or not the channel is enabled** (its set input isn't gated by $4015; die).

Same-cycle cases (P = put cycle of quarter pulse, G = P-1). Blargg's readme says these were never worked out by test; **die only**:

| Write in G of | Effect on the pulse at P |
|---|---|
| $4003 / $4007 / $400F (restart) | not seen by this pulse; the flag stays set and acts on the next quarter pulse |
| V (bits 3-0) | if this pulse reloads the divider, it reloads the **new** V |
| loop (bit 5) | new loop value decides whether decay wraps to 15 (while the length counter's halt uses the old value for a half pulse in the same cycle) |

## 6. Sweep (pulse channels)

- Target period, computed continuously from the current 11-bit period t and shift s [Swp wiki], [Die]:
  - negate 0: t + (t >> s)
  - negate 1, pulse 1: t - (t >> s) - 1 (its adder has no carry in: ones' complement)
  - negate 1, pulse 2: t - (t >> s)
  - The wiki clamps negative results to 0. It can't matter: they arise only for shift 0 (never written back) or for periods that are muted.
- Muting (volume forced to 0), independent of enable, shift and divider:
  1. t < 8;
  2. negate 0 and target > $7FF (also for shift 0, where target = 2t: t >= $400 mutes). With negate 1 there is never overflow muting.
- **Source disagreement on 1:** [Swp], [Pul] wiki say t < 8. The die page says "less than 4 (bits 10-2 all zero)" in text and drawing. 8 is the long-standing measured figure; use 8 (open question 1).
- On each half pulse, both based on the state before the pulse:
  - if divider = 0 and enable = 1 and shift != 0 and not muted and length nonzero: period = target. (The length condition is die only; the wiki doesn't list it. It is inaudible, as the channel is silent.)
  - if divider = 0 or reload flag set: divider = P, reload flag cleared; else divider - 1.
- Writing $4001/$4005 sets the reload flag, no other immediate effect, but its negate/shift bits change muting at once.
- A reload caused by the flag with divider nonzero doesn't update the period.
- The sweep rewrites the same period register that $4002/$4003 write.

Same-cycle cases, **die only** (P = put cycle of half pulse, G = P-1):

| Write in G of | Effect on the pulse at P |
|---|---|
| $4001/$4005 | the reload flag isn't seen until the next half pulse; enable, "shift != 0" and mute tests use the new bits; the sum written back was captured before the write (old shift/negate); if the divider reloads it takes the new P |
| $4002/$4003 (or 6/7) | if this pulse writes the period, it writes the target computed from the old period, so the CPU's write to the period is lost |

If the same half pulse takes the length to 0, whether the period update still happens is a race in the circuit; inaudible.

## 7. Channel timers and sequencers

### Pulse
- Timer: 11-bit down counter stepped once per APU cycle, on put cycles (phi1). At 0 it reloads the current period register t and steps the sequencer. Period t+1 APU cycles = 2(t+1) CPU cycles; waveform 16(t+1) CPU cycles. [Pul wiki], [Die]
- New period values take effect only at the next reload.
- It runs always: disabled, muted, or length 0.
- Sequencer: 3-bit counter, counts **down**: 0, 7, 6, 5, 4, 3, 2, 1. Output by counter value:

| Counter | 0 | 7 | 6 | 5 | 4 | 3 | 2 | 1 |
|---|---|---|---|---|---|---|---|---|
| duty 0 (12.5%) | 0 | 1 | 0 | 0 | 0 | 0 | 0 | 0 |
| duty 1 (25%) | 0 | 1 | 1 | 0 | 0 | 0 | 0 | 0 |
| duty 2 (50%) | 0 | 1 | 1 | 1 | 1 | 0 | 0 | 0 |
| duty 3 (75%) | 1 | 0 | 0 | 1 | 1 | 1 | 1 | 1 |

  (time order left to right; wiki and die tables agree)
- $4003/$4007 write: counter = 0 in phi2. The timer keeps its phase, so the first output step after the write comes at the next timer reload. Works also when the channel is disabled. (die)
- Die only: if that write falls in the get cycle right before the put in which the timer reloads, the reset is lost (the step overwrites it with the old count - 1).
- Duty bits act live. UA6527-family clones have duty 1 and 2 swapped in most revisions. [CPU variants]
- Output = volume if (sequencer 1 and not muted and length nonzero), else 0. The gating is sampled once per APU cycle (phi1 of get); the volume isn't. (die)

### Triangle
- Timer: 11-bit down counter stepped **every CPU cycle**; at 0 reloads t and steps the sequencer if length > 0 **and** linear > 0. Period t+1 CPU cycles; waveform 32(t+1). [Tri wiki], [Die]
- Die only: with length = 0 the timer is frozen too; with only linear = 0 it keeps running. The wiki doesn't say. Affects just the phase of the first step after restarting (open question 3).
- Sequencer: 5-bit up counter, output 15, 14, ... 1, 0, 0, 1, ... 14, 15. When stopped, it holds its value (constant output, no pop to 0). No register resets it except the test register; console reset sets it to the start (output 15). [Tri wiki], [Power wiki], [Die]
- Ultrasonic case: t = 0 gives fCPU/32 = 55.9 kHz, t = 1 gives fCPU/64 = 28 kHz. The hardware really runs through all steps; heard is roughly the average, 7.5. The chip does nothing special for small t. [Tri wiki]
- Linear counter (7 bits), on each quarter pulse, in this order [Tri wiki], [Die]:
  1. reload flag set: linear = reload value ($4008 bits 6-0); else if nonzero: linear - 1.
  2. if control bit ($4008 bit 7) = 0: reload flag cleared.
- So with control = 1 the counter reloads at each quarter pulse and picks up new $4008 values.
- $400B sets the reload flag in phi2 (not gated by $4015; die).
- Same-cycle, die only: $400B written in G (get before the quarter pulse): not seen by that pulse, flag survives to the next. $4008 written in G: the new reload value is used if the pulse reloads; the new control bit decides whether the flag is cleared.
- Sequencer stops/starts at once when either counter reaches or leaves 0.

### Noise
- Period in CPU cycles between shifts [Noi wiki]; NTSC values recomputed from the die's 11-bit timer LFSR table (seed table, taps bits 0 and 2): all 16 agree.

| Index | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | A | B | C | D | E | F |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| NTSC, Dendy | 4 | 8 | 16 | 32 | 64 | 96 | 128 | 160 | 202 | 254 | 380 | 508 | 762 | 1016 | 2034 | 4068 |
| PAL 2A07 | 4 | 8 | 14 | 30 | 60 | 88 | 118 | 148 | 188 | 236 | 354 | 472 | 708 | 944 | 1890 | 3778 |

  Letterless RP2A03 (1983-84): index F = 2046, and no mode bit. [Noi wiki], [CPU variants]. Dendy = NTSC table is implied by "Famicom clone", not stated outright.
- Steps on put cycles. A new $400E period is used from the next timer reload; a new mode bit from the next shift. (die) The timer runs always.
- Shift register, 15 bits: feedback = bit 0 XOR bit 1 (mode 0) or bit 0 XOR bit 6 (mode 1); shift right; feedback into bit 14. All-zero state feeds in a 1. (die)
- Sequence length 32767 (mode 0); 93 or 31 (mode 1) depending on the state when switched on. (recomputed: 352 loops of 93, one of 31)
- Output = 0 if bit 0 = 1 or length = 0, else the envelope volume. (live, no latch; die)
- Power-on: sources differ, $0000 ([Power wiki]) or 1 ([Noi wiki]); both give the same state after one shift, because of the all-zero rule. Reset leaves it alone.

## 8. Reads of write-only registers
$4000-$4014, $4018-$401F: nothing drives the bus; open bus, both internal and external ($40 for LDA absolute). Measured by [AC DMA + Open Bus 1] for $4000. No side effects.

## 9. State at power-on and reset

| Item | Power-on [Power wiki] | Reset |
|---|---|---|
| $4000-$400F registers | 0 | kept: duty, volume, sweep, halt, periods. The noise period index (bits 0-3 of $400E) **is** reset to 0 per the die; the wiki's table has "unchanged ?" |
| Enables, all lengths | 0 | 0 (measured, 4015_cleared) |
| Halt flags | 0 | kept: [apu_reset len_ctrs_enabled] halts the triangle before reset and expects it still halted after (measured) |
| Envelope divider and decay, sweep divider, pulse timers and duty counter, triangle timer, linear counter | 0 | 0 (die: all have a reset input) |
| Triangle sequencer | unknown per wiki | start, output 15 |
| Noise shift register | 0 (or 1) | kept |
| Test-mode lock bit | 0 | 0 |
| Envelope/linear/sweep reload flags | ? | not connected to reset (die) |

## 10. Test registers $4018-$401A (2A03G, 2A03H, some clones; needs pin 30 high)

| Access | Content |
|---|---|
| read $4018 | bits 7-4 pulse 2 output, 3-0 pulse 1 output |
| read $4019 | bits 7-4 noise output, 3-0 triangle output |
| read $401A | bits 6-0 DMC level; bit 7 open |
| write $401A | bit 7 = lock: pulse and noise output their volume constantly, triangle and DMC stop advancing; bits 4-0 = triangle sequencer value |

[NESdev Wiki "CPU Test Mode"], [Die regs page]. In consoles pin 30 is grounded: reads of $4018-$401A don't select anything (open bus) and writes to $401A do nothing, since the select lines are gated by the pin. (die)
2A03E, 2A07: the pin is a READY input instead and the registers don't exist. With test mode on, the joypad reads are off. No console software can see any of this.

## 11. Mixer
[NESdev Wiki "APU Mixer"]. pulse1, pulse2, triangle, noise: 0-15; dmc: 0-127; a group whose inputs are all 0 gives 0.

- pulse_out = 95.88 / (8128 / (pulse1 + pulse2) + 100)
- tnd_out = 159.79 / (1 / (triangle/8227 + noise/12241 + dmc/22638) + 100)
- output = pulse_out + tnd_out. The two groups are separate pins and don't affect each other; within a group they do. blargg's apu_mixer checks this by cancelling each channel with the DMC level.
- Table form: 95.52 / (8128/n + 100), n = pulse1 + pulse2; and 163.67 / (24329/n + 100), n = 3 triangle + 2 noise + dmc (within about 4%).
- Filters after it: NES first-order high-pass 90 Hz, first-order low-pass 14 kHz; Famicom high-pass 37 Hz.

## 12. Open questions

1. **Pulse mute at t < 8 or t < 4.** Needs test mode or an audio recording: play t = 4, 5, 6, 7 with constant volume 15 and record the pin; or on a console with pin 30 high read $4018.
2. **Length load in G with halt on** (section 2). Experiment: halt on, length 6 loaded, reload with 2 at W+14915, then clear halt and count clocks to silence with $4017 = $80 writes: 6 means lost, 2 means kept.
3. **Triangle timer frozen at length 0?** Audio only, or $4019 in test mode.
4. **Envelope, sweep, linear counter writes in cycle G**: audio only. Blargg says "not documented". Experiment for the linear counter or envelope: record output after writing $400B/$4003 at G-1, G, P of a quarter pulse and see if the restart is one quarter late.
5. **Sweep overwriting a period write in G**: play a pitch, write $4002 at G of a half pulse where the sweep fires, and record the resulting pitch.
6. **Duty reset lost in the cycle before a timer step**: record the phase, or $4018 in test mode.
7. **Noise period index after reset** (0 per die, "unchanged ?" per wiki): press reset with $400E = $0F set, enable noise without writing $400E, record.
