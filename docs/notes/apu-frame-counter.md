# APU frame counter, frame IRQ flag, $4017, reset

Sources are named in brackets. Short names used:

- **[FC wiki]** NESdev Wiki "APU Frame Counter", last edited 9 Oct 2026. **[APU wiki]** NESdev Wiki "APU", 17 Oct 2026.
- **[Power wiki]** NESdev Wiki "CPU power up state" and its talk page (Quietust 2011, from the die).
- **[Fiskbit]** NESdev Wiki "User:Fiskbit". **[CPU variants]** NESdev Wiki "CPU variants".
- **[Die]** Breaking NES wiki, 2A03 timing generator page and its logic diagrams (SoftCLK, SoftCLK_Control, SoftCLK_SRBit, SoftCLK_PLA, ACLK_Gen, Length_Control).
- **[2005]** blargg_apu_2005.07.30 readme, tests.txt and sources. **[apu_test]**, **[apu_reset]**, **[pal]** (pal_apu_tests): the same author's later sets.
- **[AC]** AccuracyCoin README (error-code text only).

Status words: **measured** = a test ROM that its author ran on a console checks it, or a wiki measurement. **die** = follows from the circuit
diagram, not separately measured. **inferred** = my reading of the two together.

---------------------------------------------------------------------------------------------------------

## 1. Time base

- The APU's divide-by-two makes CPU cycles alternate between **get** and **put**. One APU cycle here = one get cycle followed by one put cycle.
- Each CPU cycle has phi1 (first half: address set-up; APU internal clocking happens here) and phi2 (second half: data; every CPU register write
  acts here, because the write strobes are blocked during phi1). [Die]
- The APU has two internal clocks, each active only in phi1 [Die]:

| CPU cycle | clock active in its phi1 | what it does everywhere in the APU |
|---|---|---|
| get | ACLK1 | captures: input latches of counters and control flags look at the current state; the frame counter's new state appears |
| put | ACLK2 | acts: the captured decision is carried out (counters step or load, half/quarter pulses fire, frame counter is told to step or reset) |

- So everything the frame counter does to the channels happens at the **start (phi1) of a put cycle**, and is based on what was
  captured at the **start of the get cycle just before it**. A CPU write lands in phi2, after either. This one rule explains all the edge cases below
  and in apu-channels.md. (die; agrees with every measured case.) The wiki's talk page says the same: APU clocks happen while M2 is low, CPU accesses while
  M2 is high, so the two never coincide.
- The assignment get = ACLK1 cycle, put = ACLK2 cycle: [FC wiki] tables list clocks on PUT and the counter wrap on GET, and the DMA circuit agrees.

"Effect at cycle N" below means at phi1 of N: a CPU read in cycle N already sees it; a CPU write in cycle N comes after it.

## 2. The sequence

The counter is a 15-bit shift register that advances once per APU cycle and is decoded at fixed positions. I ran the shift register numerically against
the PLA bit table from the die: the decoder rows hit at states 3728, 7456, 11185, 14914 and 18640, exactly the wiki's NTSC figures. (die, checked)

State number k means: k APU cycles after the state-0 cycle. State k is present for one get cycle and the put cycle after it.
Pulses fire in the put cycle of the state. Lengths: the state after the last one is 0 again.

| State (APU cycles) NTSC | State PAL (2A07) | Quarter pulse (envelopes, linear counter) | Half pulse (length, sweep) | Frame IRQ set |
|---|---|---|---|---|
| **4-step** (bit 7 = 0) | | | | |
| 3728 | 4156 | yes | - | - |
| 7456 | 8313 | yes | yes | - |
| 11185 | 12469 | yes | - | - |
| 14914 | 16626 | yes | yes | yes, held during both cycles of this state |
| total length 14915 | 16627 | (29830 / 33254 CPU cycles) | | |
| **5-step** (bit 7 = 1) | | | | |
| 3728 | 4156 | yes | - | - |
| 7456 | 8313 | yes | yes | - |
| 11185 | 12469 | yes | - | - |
| 14914 | 16626 | nothing happens | nothing | never |
| 18640 | 20782 | yes | yes | never |
| total length 18641 | 20783 | (37282 / 41566 CPU cycles) | | |

[FC wiki] both tables; NTSC confirmed by [Die]; both confirmed by the CPU-cycle numbers in the tests (section 4).

- In every state that has both pulses they fire in the same half cycle. (die)
- **Dendy** (UA6527P, master / 15): uses the NTSC sequence. "Cycle reference chart" gives 59.46 Hz = 1773448 / 29830 approx.; forum thread
  t=9011 (Eugene.S, 2016) measured NTSC-speed frame IRQs on a 6527P chip and most of blargg's NTSC APU tests passed there. (measured, coarse: no cycle-exact Dendy listing exists.)

## 3. $4017 write

Bit 7 = mode (1: 5-step). Bit 6 = IRQ inhibit. Other bits unused. Reading $4017 is controller port 2, unrelated.

Let W = the CPU cycle of the write (its last cycle; for STA absolute the 4th).

| Write lands on | Cycle where the reset pulse acts (and, if bit 7 was written 1, one quarter + one half pulse) | First cycle of state 0 |
|---|---|---|
| put | W+2 (a put) | W+3 (a get) |
| get | W+3 (a put) | W+4 (a get) |

- [FC wiki]: "3 CPU cycles after" if the write is during an APU cycle, "4" if between; that is the state-0 column. The pulse one cycle earlier is die,
  and is what makes the tests' "mode 1: step 0" clock visible.
- With bit 7 = 0 no pulse is generated by the write. [2005] test 01 codes 4 and 5, [apu_test] 1 codes 4 and 5: measured.
- Each write with bit 7 = 1 pulses once; two consecutive STA $4017 with $80 clock length twice. [apu_test] 1-len_ctr codes 4 and 8.
- What takes effect at once, in phi2 of W (die):
  - the inhibit bit: while it is 1 the IRQ flag is held clear (exception in section 5.3);
  - the mode bit's gate on the IRQ flag: once mode 1 is written the flag can't be newly set.
- What takes effect at the next get cycle's phi1: which decoder row (14914) is enabled for the clocks and wrap. (die)
- The **old sequence keeps running until the reset pulse**: a step whose pulse is due at a put cycle P still fires if P <= reset cycle (W+2 or W+3).
  [2005] readme says it as "the previous mode shows through for the first few clocks", without exact numbers. If P equals the reset cycle and mode 1
  was written, the old pulse and the immediate pulse are one and the same, so counters clock once, not twice. If P is two cycles before the reset cycle
  (write on get, P = W+1) and mode 1 is written, both fire: two clocks two cycles apart. (die, not measured)

### Writes near the end of the 4-step sequence (die; S = first cycle of the IRQ state, a get; its clock pulse is at S+1)

| W | reset acts at | value written | what happens |
|---|---|---|---|
| S-4 (get) or S-3 (put) | S-1 | any | the final state is never reached: no clocks from it, no IRQ |
| S-2 (get) or S-1 (put) | S+1 | mode 0, inhibit 0 | final state still runs: clocks at S+1, flag set |
| S-2 or S-1, old mode was 5-step | S+1 | mode 0, inhibit 0 | the 14914 state now counts as a 4-step final state: clocks at S+1 and the flag is set |
| S-2 or S-1 | S+1 | mode 1 | flag not set (mode gate already closed); clocks at S+1 come from the write (one quarter, one half) |
| S (get) | S+3 | mode 1, inhibit 0 | flag was already set at S and stays set; clocks at S+1 (old) and again at S+3 (new) |
| S (get) | S+3 | inhibit 1 | flag cleared at once; clocks at S+1; also at S+3 if mode 1 |
| S+1 (put) | S+3 | mode 1 | clocks at S+1 already done; again at S+3 |

## 4. CPU-cycle numbers after a write (what the tests measure)

For a write **on a put cycle** W (this is the alignment the tests synchronise to; add 1 to every number for a write on a get cycle).
"Clock" = cycle at which a CPU read of $4015 first sees the new length state.

| Event, 4-step | NTSC | PAL | Evidence |
|---|---|---|---|
| quarter 1 | W+7460 | W+8316 | derived |
| half + quarter 2 | W+14916 | W+16630 | measured: read at 14915 not yet, 14916 done [apu_test 5]; PAL 16629 / 16630 [pal 05] |
| quarter 3 | W+22374 | W+24942 | derived |
| IRQ flag first reads 1 | W+29831 | W+33255 | measured: 29830 reads 0, 29831 reads 1 [2005 07]; PAL 33254 / 33255 [pal 07] |
| half + quarter 4 | W+29832 | W+33256 | measured: 29831 / 29832; PAL 33255 / 33256 |
| state 0 again | W+29833 | W+33257 | derived |
| next half | W+44746 | W+49884 | measured: 44745 / 44746; PAL 49883 / 49884 |

| Event, 5-step | NTSC | PAL | Evidence |
|---|---|---|---|
| immediate half + quarter | W+2 | W+2 | die; the tests only show it is done within a few cycles |
| quarter | W+7460 | W+8316 | derived |
| half + quarter | W+14916 | W+16630 | measured (same reads) |
| quarter | W+22374 | W+24942 | derived |
| half + quarter | W+37284 | W+41568 | measured: 37283 / 37284; PAL 41567 / 41568 |
| next half | W+52198 | W+58196 | measured: 52197 / 52198; PAL 58195 / 58196 |

Quarter pulses 1 and 3 can't be read by the CPU, so nothing measures them to the cycle; wiki and die agree on them.

**Off-by-one in blargg's prose.** The timing lists in the [2005] and [pal] readmes give most events one lower (length at 14915, IRQ at 29830-29832) because
they count in "clocks since", with the length clock placed at the end of the get cycle. The test *sources* state the read cycle, and those are the numbers above. Follow the table, not the readme's list.
Older die notes on the wiki talk page (7456, 14912, 22370, 29828, 37280 CPU cycles after state 0) are exactly twice the state numbers of
section 2: CPU cycles from the state-0 cycle to the get cycle of each state. Add 1 for the put cycle where the pulse acts.

## 5. Frame IRQ flag ($4015 bit 6 and the CPU's IRQ line)

Let S = first cycle of the 4-step final state (a get), S+1 its put, S+2 the get of state 0.
(S = state-0 cycle + 29828 NTSC, + 33252 PAL; S = W+29831 / W+33255 after a put write.)

### 5.1 Setting
- Set condition is held **continuously through S and S+1**, from phi1 of S until the state changes at phi1 of S+2, if mode is 0. (die)
- The CPU's IRQ input goes active at phi1 of S if inhibit is 0, i.e. it is low for the phi2 of S. (die)
- [2005] and [FC wiki] describe it as "set three times in a row" (S, S+1, S+2). Equivalent in all observable cases: the third "set" is the tail of the hold condition outlasting
  a clear done by a read in S+1.
- Earliest IRQ handler start: 29833 cycles after a put write NTSC, 33257 PAL. [2005 08], [pal 08], measured. Consistent with the line being sampled in phi2 of S as the
  second-to-last cycle of an instruction, last cycle S+1, interrupt sequence starting at S+2 = W+29833.

### 5.2 Clearing
- By a CPU **read of $4015** (in phi2 of the read), by **$4017 with bit 6 = 1** (phi2 of the write), and by reset. Nothing else:
  $00 or $80 to $4017 leaves it set. [2005 03], [apu_test 3], [AC Frame Counter IRQ 5, 8, 9], measured.
- A $4015 *write* does not touch it (that clears the DMC flag). A $4015 read does not touch the DMC flag. [APU wiki]
- Reads that coincide with setting:

| $4015 read in cycle | bit 6 read | flag afterwards | Evidence |
|---|---|---|---|
| S-1 | 0 | gets set at S | measured [2005 07 code 2], [AC E] |
| S | 1 | still set | measured [AC F] |
| S+1 | 1 | still set | measured [2005 07 code 4], [AC G] |
| S+2 | 1 | cleared | measured [2005 07 code 5], [AC H] |

- During a read in S or S+1 the CPU's IRQ line is released for the phi2 of that read, then goes active again with the next phi1. (die)

### 5.3 Get/put phase of what bit 6 shows
Bit 6 does not come from the flag itself but from a copy taken in phi1 of every **get** cycle. (die: the status latch is clocked by ACLK1.)
The CPU IRQ line comes from the flag directly, no copy.

| Read that clears | flag / IRQ line | bit 6 for a further $4015 read in the next cycle |
|---|---|---|
| in a get cycle | clear from phi2 of that cycle | next cycle is a put: copy not refreshed, **still reads 1** |
| in a put cycle | clear from phi2 of that cycle | next cycle is a get: copy refreshed, **reads 0** |

Measured by [AC Frame Counter IRQ 6 and 7]: cleared on the put->get transition, not yet on the get->put transition.
It matters only for back-to-back reads of $4015: a halted CPU repeating the read during DMA, or an instruction with a dummy read.
A get read followed by a put read returns 1, 1; a put read followed by a get read returns 1, 0.

### 5.4 Bit 6 with inhibit on
With mode 0 and inhibit = 1, bit 6 still **reads 1 in cycles S and S+1**, and 0 in S-1 and S+2; no IRQ is raised. Measured by [AC I, J, K, L, M]:
0 at 29827, 1 at 29828 and 29829, 0 at 29830, counted from the state-0 cycle. The circuit shows why: inhibit holds the output side of the flag, while the status copy looks at the set side,
which the set condition drives directly. In mode 1 the condition is off, so bit 6 never reads 1. [AC 3, 4]
(A read in S or S+1 with inhibit on has no lasting effect.)

### 5.5 $4015 read phase and other bits
All other $4015 bits: see apu-channels.md.

## 6. Power-on and reset

### What reset changes (die list by Quietust on the [Power wiki] talk page; tables on [Power wiki])

| Item | Power-on | Reset button |
|---|---|---|
| $4017 bits 6-7 | 0 (4-step, IRQ enabled) | **kept**: not connected to reset |
| Frame counter state | state 0 | restarted, except on the 1983-84 letterless RP2A03, where it keeps running (missing transistor) [CPU variants], [Power wiki] |
| Frame IRQ flag | 0 | 0 [apu_reset irq_flag_cleared, measured] |
| Channel enables ($4015 bits 0-4) | 0 | 0 [apu_reset 4015_cleared, measured] |
| Length counters | 0 | 0 |
| get/put alignment against the CPU | random | random [2005], [Fiskbit] |

- [apu_reset] readme: at reset the mode is unchanged "but the IRQ inhibit flag is sometimes cleared". The die has no path that would do it; [Power wiki] says unchanged. Its test only
  requires the mode to be kept and the counter restarted (write $40 before reset: length must still clock in the 4-step rhythm; write $80: in the 5-step rhythm). **Disagreement; keep both bits.**
- The register retains $80 across reset, so the restart also gives the immediate half and quarter pulse of a mode-1 write (die). Not observable through length, since all lengths are 0 then.

### Timing
- Behaves as if the kept value ($00 at power-on) were written to $4017 **9 to 12 CPU cycles before the first instruction's first cycle**.
  [2005 09], [apu_reset 4017_timing]: measured; "after being powered off for a minute usually 9". The test accepts 6 to 12.
- Die, for modelling it: while reset is held, both APU clocks run every cycle and the divide-by-two is held. The first CPU cycle after release is always a **get**, the next a put.
  The restart then behaves like a $4017 write in the release cycle with **put** timing: reset pulse 2 cycles later, state 0 at 3.
  What varies is how many cycles the CPU takes from there to its first instruction, which gives both the spread 9-12 and the random get/put alignment of the
  first instruction (delay even: first instruction cycle is a put; odd: a get, counting the pretended write as a put at cycle 0). (inferred)
- With delay D, S for the first frame IRQ is at first-instruction cycle 29831 - D.
- [2005 09] with D = 10: reads at 29818 (from its start) see 0, 29824 sees the flag set and the read after it 0.
- Channels, $4015 and $4017 all work immediately after both power-on and reset; there is no warm-up. [apu_reset works_immediately], measured.
- Rest of the reset table for channel registers: apu-channels.md section 9.

## 7. Open questions

1. **$4017 write 1-3 cycles before a step** (the "show through" table in section 3): only die-derived. Experiment: enable pulse 1, load length 2, begin 4-step on a known alignment, write $80 at
   each of W = P-3 .. P+1 around the half pulse at +14916, then read $4015: the bit is 0 only if two half clocks happened. A write on get at P-1 should give two.
2. **Is $4017 bit 6 ever cleared by reset?** Experiment: write $40, press reset many times, wait 30000 cycles, read $4015 bit 6 (or IRQ), count.
3. **Flag set and $80 written in cycle S**: die says the flag stays set. Experiment: write $80 at S-1, S, S+1 and read $4015 afterwards: expect 0, 1, 1.
4. **Distribution of the 9-12 cycle delay** at power-on against reset, per console: 4017_timing prints one value per run; only "usually 9" is recorded. An emulator can pick any; 9 or 10 satisfy the tests
   ([2005 09] fails sometimes at 11-13 and always at 14, per its source: "an extra delay of 1-3 causes failure sometimes, 4 always").
5. **Dendy** to the cycle: run the NTSC apu_test 5 and 6 on a UA6527P; the forum only says "most passed".
6. **Early RP2A03 reset**: the counter isn't restarted; does the pending immediate pulse still occur in mode 1? No source.
