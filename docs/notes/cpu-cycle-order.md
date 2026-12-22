# Order of events inside a CPU cycle

Behaviour notes from hardware sources, written Dec 22, 2026. Tags used on each fact:
**[M]** measured on a console or proved by a test ROM that passes on one; **[C]** read from the chip (die trace, Visual 6502/2A03
simulation); **[W]** stated by the NESdev Wiki without a named measurement; **[I]** inferred here from the others (the reasoning is given).

Words used:
- **get / put**: the two alternating kinds of CPU cycle. DMA may read only on a get and write only on a put. They are the two halves of one
  APU cycle (Visual 2A03's apu_clk1 / apu_clk2). [W: DMA page, rev. Jan 19, 2026]
- **φ1 / φ2**: first and second half of the CPU cycle. **ACLK1 / ACLK2**: the APU's own two non-overlapping clocks, at half the CPU rate.
- "+n" means n CPU cycles after the cycle named. The write cycle itself is +0. A write in STA abs is on the 4th (last) cycle.

## 1. Clocks

| | NTSC 2A03 + 2C02 | PAL 2A07 + 2C07 | Dendy UA6527P + UA6538 | Source |
|---|---|---|---|---|
| Master clock | 21.47727 MHz | 26.6017 MHz | as PAL | CPU pinout (rev. Oct 3, 2026), Cycle reference chart (rev. Oct 12, 2026) |
| Master clocks per CPU cycle | 12 | 16 | 15 | same |
| Master clocks per PPU dot | 4 | 5 | 5 | same |
| Dots per CPU cycle | 3 | 3.2 | 3 | same |
| CPU cycle | 558.73 ns | 601.46 ns | - | Breaking NES, clkgen |
| APU cycle | 1117.46 ns | 1202.93 ns | - | same |

- Power-on alignment between the CPU and APU halves is random: the first CPU cycle can be a get or a put. [W: DMA] So get/put isn't "even/odd
  CPU cycle since power-on"; it is a separate phase, constant until the next power-on. Whether /RES alone can change it: open question 1.

## 2. One CPU cycle, NTSC, in master clocks

A CPU cycle begins when M2 (and φ2) falls. [W: CPU pinout]

| Master clock from cycle start | Event | Source |
|---|---|---|
| 0 | φ2 and M2 fall, φ1 begins. The previous cycle's read data, /NMI and /IRQ are captured by this edge | Ulfalizer's user page: IRQ and NMI "sampled on the falling edge of φ2" [C]; CPU pinout: reads taken from the bus during φ2 |
| 0 onward | Address and R/W for this cycle are put out; they hold for the whole cycle | CPU pinout; Ulfalizer (address stable at most ~300 ns after φ1 starts, a datasheet figure) |
| 0 - 6 | φ1. 6502-side "set address and R/W". APU register reads and writes are inactive | Breaking NES, clkgen, clock distribution item 8 [C] |
| 4.5 | M2 rises. External chip selects ($2000-$3FFF, $6000+, $8000+) go active here for this cycle's access | duty 15/24: CPU pinout; the rise is 1.5 master clocks before φ2's: Breaking NES, pads, M2 [C]; "low 4.5, high 7.5": Ulfalizer |
| 6 | φ1 ends, φ2 begins. Internal φ2 is exactly half of the cycle | CPU pinout |
| 6 - 12 | φ2. Read: the addressed device drives the bus. Write: the CPU's (or DMA unit's) data is on the bus, never sooner than φ2. APU register reads drive the internal bus and APU register writes go through in this half | CPU pinout; Breaking NES clkgen |
| 12 | = 0 of the next cycle | |

M2 by chip:

| Chip | M2 high | M2 high, master clocks | M2 rises at | In dots | Source |
|---|---|---|---|---|---|
| 2A03E/G/H | 15/24 of a cycle, 350 of 559 ns | 7.5 of 12 | 4.5 | 1 7/8 of 3 | CPU pinout |
| First 2A03 (no letter) | 17/24, 396 of 559 ns | 8.5 of 12 | 3.5 | 2 1/8 of 3 | CPU pinout |
| 2A07 | 19/32, 357 of 601 ns | 9.5 of 16 | 6.5 | 1.9 of 3.2 | CPU pinout |
| UA6527P | no figure found | - | - | - | open question 2 |

The "rises at" column is [I]: the high time subtracted from the cycle, with the fall at the cycle boundary. The 2A03 letter chips' 4.5 agrees with
two independent sources. φ1/φ2 split on the 2A07: 8 + 8 [I, by the same half-cycle rule].

What a CPU-side model needs from this: reads take the bus value as it stands at the *end* of the cycle; writes are visible to outside chips
in the last 6 to 7.5 master clocks; interrupt lines are looked at once, at the end of the cycle, after the bus access has had its effect
on lines that it changes (a $2002 read that releases /NMI during φ2 releases it before the sample). [I]

## 3. Where the APU acts in the cycle

| Fact | Source |
|---|---|
| The APU's clocks are derived from φ1/φ2 at half rate. ACLK1 and ACLK2 never overlap and aren't exact complements | Breaking NES, clkgen [C] |
| APU state changes (its "cycles") happen while M2 is low; CPU reads and writes happen while M2 is high. So a CPU write never coincides exactly with an APU step | Quietust, Talk:APU Frame Counter, Jul 13, 2011 [C] |
| The DMA units: φ1 is used only to detect that the 6502 is in a read cycle, φ2 to load read data into the DMA buffer. Everything else in both units is clocked by the ACLK pair | Breaking NES, dma and dpcm [C] |
| OUT0-2 ($4016 writes) pass through a latch clocked by an ACLK2, so the pins don't change at the write but at the APU's phase | Breaking NES, clkgen, ACLK5 [C]; see AccuracyCoin "Controller Strobing" 3 and 4 in apu-dma-tests.md |
| Square timer registers ($4002/3/6/7) and the noise and length control also use local ACLK2 copies | same, ACLK3 and ACLK4 [C] |
| Frame IRQ and DMC IRQ are combined, then combined with the /IRQ pin, then go to the 6502 by plain gates with no clocked stage between | Breaking NES, core, "/NMI and /IRQ" [C] |
| /NMI goes from the pin to the core through inverters only | same [C] |

A useful ordering inside one CPU cycle [I, from the rows above and the checks in section 4]:
1. φ1: the APU step belonging to this cycle (frame counter flag set, length/envelope clocks, delayed register effects) has its result.
2. φ2: the CPU's or DMA's bus access. A $4015 read sees the state after step 1.
3. End of φ2: read data, /NMI and /IRQ captured. An IRQ flag that step 1 raised is seen by this same cycle's sample.

### When a register write takes effect

These are the only delays that depend on the phase. "Next get" etc. are the cycle in whose φ1 the effect is there.

| Write | On a put cycle | On a get cycle | Source |
|---|---|---|---|
| $4017: frame counter is in its first state (the reset pulse, and the 5-step mode's immediate clocks, act one cycle before: +2 / +3, a put; see apu-frame-counter.md) | +3 (a get) | +4 (a get) | APU Frame Counter (rev. Oct 9, 2026): 3 cycles if written "during an APU cycle", 4 if "between"; which of these is put: [I], see below |
| $4015 bit 4 set with an empty buffer: the load DMA's halt cycle | +3 (a get) | +4 (a get) | DMA page: halts on a get in the 2nd APU cycle after the write, the 3rd or 4th CPU cycle; AccuracyCoin "DMA Landing on Write" 7 and 8: get = 4, put = 3 [M]. An uncommon power-on state takes one APU cycle more (its success code 2) |
| $4014: OAM DMA's halt | +1, then one alignment cycle, first read at +3 (a get): 514 total | +1, first read at +2 (a get): 513 total | DMA page |
| $4016 bit 0: controllers strobed (OUT0 pin) | not at the put->get edge right after the write, but at the get->put edge after that | at the get->put edge right after the write | AccuracyCoin "Controller Strobing" 3 and 4: strobed on get->put, not on put->get [M]; rows [I] from that; see controllers.md |
| $4015 read clearing the frame IRQ flag | flag drops at the end of this cycle | flag drops at the end of the *next* cycle (a put) | AccuracyCoin "Frame Counter IRQ" 6 and 7: cleared at put->get, not at get->put [M] |

Proof that a $4017 write with the short delay is on a put [I, two independent ways]:
- `cpu_interrupts_v2/4-irq_and_dma.s` synchronises so that its $4017 write has the short delay, then writes $4014 at 29842 - d cycles later. For even
  d (the same phase as the $4017 write) its expected output needs the OAM DMA to last 514 cycles, for odd d 513 (worked out in apu-dma-tests.md). The DMA page
  gives 514 for a $4014 write on a put. So the short-delay write is on a put.
- In both cases the effect then lands on a get, as the APU's own clocks need.

### Frame IRQ timeline (NTSC, 4-step, $4017 written on a put at +0)

| Cycle | Phase | Flag at the φ2 read of $4015 | /IRQ sample at end of cycle | A read of $4015 here |
|---|---|---|---|---|
| +29830 | put | 0 | high | returns 0; clear at the end of +29830; the flag is still set at +29831 |
| +29831 | get | 1 (first set) | low | returns 1; clear due at the end of +29832; set again at +29833 |
| +29832 | put | 1 (set again) | low | returns 1; clear at the end of +29832; set again at +29833 |
| +29833 | get | 1 (set for the last time) | low | returns 1; clear at the end of +29834; stays clear |
| +29834 on | | 1 until read | low until cleared | returns 1 |

Sources: apu_test 6 (reads at 29830 clear, 29831 set; read at 29832 then set again; read at 29833 then clear) [M]; AccuracyCoin "Frame Counter
IRQ" E-L [M]; blargg_apu_2005 08 for the IRQ sample [M, worked out in apu-dma-tests.md]. For a write on a get, add 1 to every number.
With bit 6 of $4017 set (interrupt off) the flag still reads 1 at +29831 and +29832, is 0 at +29833, and no IRQ happens. AccuracyCoin I-M counts these
from the frame counter's restart: not set at 29827, set at 29828 and 29829, not set at 29830 [M]; add 3 for cycles from a put write.
PAL: the same four rows at +33254 to +33257 (pal_apu_tests 07 and 08) [M].

## 4. Interrupt lines: sampling, detection, polling

### Stages (Visual 6502 pages kept on the NESdev Wiki; CPU interrupts page, rev. Feb 26, 2024)

| Stage | When | What |
|---|---|---|
| 0, pad | φ2 of every cycle; the value at the falling edge counts | Line state captured. A change during φ1 shows at the following φ2; a change during φ2 shows at once |
| 1, NMI | φ1 of the next cycle | Edge detector: line high in one cycle's φ2 and low in the next's. Its output then stays set until an NMI is serviced |
| 1, IRQ | φ1 of the next cycle | Level detector: output is on for that one cycle for each φ2 at which the line was low. Not remembered |
| 2, "do interrupt" | φ2 of an instruction's last cycle | (NMI latched) or (IRQ detected and I flag clear) turns the next opcode fetch into the interrupt sequence |

- Because of the one-stage delay, what decides is the line state at the **end of the second-to-last cycle** of an instruction. [C, M]
- Shortest pulse that can work: low across one φ2 end (Interrupt Recognition Stages page). [C]
- Both pending: NMI is taken, the IRQ isn't remembered (it comes again if the line stays low). [W]
- The interrupt sequence itself doesn't poll; the first handler instruction always runs. [W, C]

### I flag and polling

| Instruction | Effect | Source |
|---|---|---|
| CLI, SEI, PLP | poll happens before the new I takes effect, so the *old* I decides for the instruction boundary right after them. After CLI exactly one more instruction runs. CLI then SEI lets one IRQ in right after SEI, with I set in the pushed flags | cpu_interrupts_v2 1, tests 4-9 [M] |
| RTI | the new I counts at once: IRQ can come right after RTI | same, 10-12 [M] |
| BRK/IRQ/NMI | I set on cycle 6 | CPU interrupts |

### Branches [M: cpu_interrupts_v2 5; AccuracyCoin "Interrupt Flag Latency" 9, A, B, E]

| Branch | Polls | Line state that counts |
|---|---|---|
| Not taken, 2 cycles | before cycle 2 | end of cycle 1 (normal rule) |
| Taken, same page, 3 cycles | before cycle 2 only; none before cycle 3 | end of cycle 1. A line that falls in cycle 2 waits for the whole next instruction |
| Taken, page crossed, 4 cycles | before cycle 2 and before cycle 4 | end of cycle 1 or end of cycle 3; either is enough. An IRQ seen at the first poll still happens if the line has gone away by the second |

### Interrupt sequence and hijacking

| Cycle | Bus | Note |
|---|---|---|
| 1 | read PC | opcode thrown away for IRQ/NMI (BRK forced), PC not incremented |
| 2 | read PC | thrown away; BRK increments PC |
| 3, 4, 5 | write $0100+S three times | PCH, PCL, P (B set only for BRK/PHP). The three writes are cycles on which no DMA can halt the CPU |
| 6, 7 | read vector low, high | I set in cycle 6 |

- Vector choice: an NMI edge sampled no later than the end of cycle 4 makes a running IRQ or BRK sequence use $FFFA/B. The flags pushed are still
  the original ones (B set for BRK). [C: Interrupt Hijacking page, "no later than the end of T4", where T1 is the opcode fetch, so T4 is cycle 4; W: CPU
  interrupts, "first four ticks"; M: cpu_interrupts_v2 2 and 3]
  In the ROM's table BRK is hijacked for exactly 5 successive one-cycle positions of the edge: the last cycle of the instruction before (too late
  for that instruction's own poll) and BRK cycles 1-4. [I from the table]
- From cycle 5's φ2 to the end of the sequence, NMI recognition is held off, so the two vector bytes never come from different vectors. An NMI
  edge there is taken after the handler's first instruction, if /NMI stays low until then; if it is released before that, it is lost. [C]
- Reset uses the same seven cycles with the three writes turned into reads; S drops by 3, memory isn't changed. [M: cpu_reset]

## 5. Interrupts and DMA

| Fact | Status |
|---|---|
| A halted 6502 repeats the read it was halted on, makes no progress and services no interrupt | [W: DMA page] |
| The pad stage and NMI edge detector have no RDY input in the circuits shown (RDY enters the instruction sequencer), so they keep working on every halted cycle | [C, partly I: Breaking NES 6502 pads, interrupts and dispatch pages show no RDY there. The text doesn't say it outright] |
| An IRQ line that goes low anywhere in an OAM DMA is serviced right after the halted instruction, when the halt was on that instruction's *first* cycle (opcode fetch) and it isn't its last one | [M: cpu_interrupts_v2 4] |
| Same for the last cycle of the STA $4014 before the halt | [M: same test] |

Worked example, `STA $4014` then two NOPs, OAM DMA of 514 cycles (halt on the first NOP's opcode fetch):

| IRQ line first low at the end of | Taken after | Cycles in this window |
|---|---|---|
| last cycle of the instruction before STA, or STA cycles 1-3 | STA (4-cycle instruction: 4 positions) | 4 |
| STA cycle 4 (the $4014 write) | first NOP | 1 |
| any of the 514 DMA cycles | first NOP | 514 |
| first NOP's own completed cycle 1 | first NOP | 1 |
| first NOP's cycle 2 | second NOP | - |

So: the poll that counts is the one belonging to the cycle on which the CPU really proceeds, and the state it uses is that of the cycle just before,
whether or not that was a DMA cycle. [M for the first-cycle case, I as a general rule; open question 3]

DMA and interrupts otherwise meet in these ways:
- The DMC's own IRQ flag is raised at the DMA that fetches the last byte. AccuracyCoin "Interrupt Flag Latency" 8 checks the cycle. The get is a halted
  cycle, so the /IRQ sample at its end is low already if the flag rises in or before that φ2 (open question 4; see also apu-dmc.md).
- During the interrupt sequence's cycles 3-5 a DMA's halt attempt fails up to three times, then lands on cycle 6 (vector low byte read). [W: DMA page:
  delay up to 3 cycles] The vector was already chosen (section 4), so the DMA can't change it. [I]
- Halting on cycles 1-2 of the sequence stretches the hijack window: an NMI edge in those halted cycles comes before cycle 4 ends. [I]
- A halted read of $4015 clears the frame flag as an ordinary read does, so a DMA can drop /IRQ before the instruction polls. [I from AccuracyCoin "DMA +
  $4015 Read" 2]
- A halted read of $2002 clears the VBL flag and releases /NMI. An edge already latched isn't undone. [I]

## 6. RDY and the DMA within a cycle

- RDY is made by the OAM DMA circuit, which also takes the DMC's "ready" signal. While the DMC unit is running, the OAM unit is held in standby
  as far as the address bus and its step are concerned. [C: Breaking NES, dma]
- OAM DMA's start needs three things together: the start request (W4014, passed through an ACLK latch), φ1 = 0 (so φ2) and R/W = read. So the
  decision that a halt succeeded is taken in φ2 of a read cycle. [C: same, and its STA T0/T1 φ1/φ2 pictures: request latched after the write's cycle, start
  signal true in φ2 of the next read cycle]
- On write cycles the 6502 ignores RDY; the unit tries again each following cycle until the CPU reads. [W, C]
- Halt cycle = the first read cycle on which the attempt works. That cycle's read *is* done on the bus (with its side effects); the CPU doesn't
  use it and repeats the read when the DMA is over. [W: DMA page: "the CPU performs the read it attempted when halted"]
- The address bus multiplexer outside the core picks OAM read address, $2004, DMC address or the CPU's. The CPU core's own address keeps standing
  behind it. APU register *space* is decoded from the core's address and the register *number* (low 5 bits) from the multiplexed one. [C: Breaking NES, regs]
- Internal and external data buses are joined directly through the pads, with direction set by RD/WR. [C: pads] The exception that matters:
  a $4015 read doesn't show outside (AccuracyCoin "Internal Data Bus" 3) [M].
- Data for a DMA read is loaded in φ2 like a CPU read. [C]

2A07: the CPU can also be stopped by pulling pin 30 (RDY2); on the 2A03G that input is fixed to ready. [CPU pinout; Breaking NES core] Not
connected in a console.

## 7. CPU against PPU

### The alignments, NTSC

- A CPU cycle is exactly 3 dots, so the offset between a CPU cycle's start and the dot clock is fixed at power-on (or PPU/CPU reset): 0, 1, 2 or 3 master
  clocks. Hence four alignments. [W: PPU frame timing, rev. Oct 9, 2026]
- The PPU works on half dots too (2 master clocks each, pclk0/pclk1), so two alignments differ in which half of a dot an edge meets. [C: Ulfalizer]

Edges of one CPU cycle in dot units, a = alignment (0-3) = master clocks from a dot's start to the CPU cycle's start [I, arithmetic from section 2]:

| a | cycle start | M2 rises (4.5+a) | φ2 begins (6+a) | M2 and φ2 fall (12+a) |
|---|---|---|---|---|
| 0 | dot 0 + 0 | dot 1 + 0.5 | dot 1 + 2 | dot 3 + 0 |
| 1 | dot 0 + 1 | dot 1 + 1.5 | dot 1 + 3 | dot 3 + 1 |
| 2 | dot 0 + 2 | dot 1 + 2.5 | dot 2 + 0 | dot 3 + 2 |
| 3 | dot 0 + 3 | dot 1 + 3.5 | dot 2 + 1 | dot 3 + 3 |

(second figure: master clocks into that dot). A PPU register's select is active while M2 is high and A15-A13 = 001: 7.5 master clocks. [C: Ulfalizer]

- PAL: 16 master clocks per cycle against 5 per dot. The offset moves by 1 master clock every CPU cycle and repeats every 5 CPU cycles = 16 dots. So
  there's no fixed alignment, only a power-on phase within that pattern. [I]
- Dendy: 15 against 5, exactly 3 dots; 5 possible fixed offsets. [I]
- APU get/put adds an independent 2-way choice. [W]

### $2002 and /NMI near the VBL flag's set, NTSC

| $2002 read, relative to the flag's set | Value read | Flag after | NMI |
|---|---|---|---|
| 2 or more dots before | 0 | sets normally | normal |
| 1 dot before | 0 | never set this frame | none |
| same dot, or 1 after | 1 | cleared | none |
| 2 or more after | 1 | cleared | normal |

[W/M: PPU frame timing; this is for the alignment with the fewest special cases. In others the change can be seen 1 dot earlier or later.]
Ulfalizer's chart gives the same at finer grain: read offsets -8 and -7: flag 0, NMI happens; -6 to -1: 0, no NMI; 0 to +6: 1, no NMI; +7, +8: 1, NMI
happens. The unit isn't named; 13 offsets for about 3 dots fits one master clock per step. [C; unit I]
Why: the read pulls /NMI back up before a φ2 end has sampled it low. CPU inputs are sampled once per cycle. [W]
The flag is set at line 241, dot 1, in the dot's pclk0. [C]

Frame length: 29780 2/3 CPU cycles with rendering off, so a poll every 29781 cycles walks 1 dot per frame. [W]

## 8. PAL and other chips

- 2A07: same order within the cycle, with 16 master clocks and M2 high for 9.5. APU parts are clocked the same way; only the divider and tables differ
  in the die description. [C]
- 2A07 DMA: the halting read still happens, but the later idle cycles don't repeat the CPU's read on the bus, and DMA addresses don't trigger
  registers unless the CPU itself is reading $4000-$401F. The reason isn't understood. [W: DMA page] Details in dma.md.
- UA6527P clones: samples end 1 APU cycle later than on Ricoh chips. [W: DMA page]

## 9. Where sources disagree

| Point | Versions | Go by |
|---|---|---|
| How long after the $4017 write the restart comes | Wiki 3 or 4 CPU cycles; Quietust (Talk, Jun 29, 2011) 2 or 3 | both: the reset pulse and immediate clocks act at +2/+3, the counter's first state is at +3/+4 (apu-frame-counter.md, die reading). blargg's 29831 with the wiki's 29828 gives 3 for the first state |
| Length clocks at APU cycle 7456 or 7456.5 | wiki table 7456 (rounded); Ulfalizer (Talk, Aug 13, 2013) says blargg's tests need 7456.5, and Visual 2A03 shows the half/quarter lines change one CPU cycle after the counter's match, as the length counter drops | 7456.5 = visible from +14916 after a put write (apu-dma-tests.md) |
| OAM DMA length | Brad Taylor's old text: 512; wiki: 513/514 | wiki, and 4-irq_and_dma and sprdma_and_dmc_dma confirm 513/514 [M] |
| DMC DMA length | Brad Taylor: 2, or 1; wiki 3 or 4 (1, 2 or 3 with OAM DMA) | wiki; sprdma_and_dmc_dma confirms every one of those figures [M, apu-dma-tests.md] |
| First 2A03's M2 duty | 17/24 against 15/24 for later ones | both true, by chip |

## 10. Open questions

1. Does /RES (without power loss) change the get/put phase or the CPU/PPU alignment? Experiment: a ROM that finds the phase (OAM DMA length measured with the
   DMC, as sprdma_and_dmc_dma does) at power-on and after each of many resets, and logs it in RAM.
2. UA6527P M2 duty cycle: needs an oscilloscope; no ROM can show it directly.
3. IRQ or NMI arriving in a DMA that halts an instruction on its **last** cycle (LDA abs's data read): is it taken after that instruction, or one later? By the
   circuit (detector output passes on each cycle, poll repeated while halted) it should be after that instruction. If the poll were locked at the first
   try, one later. Experiment: 4-irq_and_dma with a DMC DMA placed on the 4th cycle of LDA abs (method of dma_2007_read), frame IRQ moved in 1-cycle steps
   over the 4 DMA cycles, printing the return address. AccuracyCoin "Interrupt Flag Latency" 8 bears on it, and passing it is a partial check.
   Same for a taken branch halted on cycle 2 or 3.
4. In which half of the DMC's last get cycle the DMC IRQ flag rises. Experiment: 1-byte sample with IRQ, get placed on successive cycles of NOPs and
   of one long instruction, return address printed.
5. NMI seen by the edge detector during a DMA: only the IRQ case has a published test (the ROM named 4-nmi_and_dma.s in the source folder is really a
   copy of the IRQ one). Experiment: same test with sync_vbl and NMI, 1-cycle steps over the OAM DMA.
6. What $4015 reads on the very cycle when a put-phase clear and a set meet. Sources above say set wins at +29833; nothing gives the order for a DMC flag set
   against a $4015 write.

## 11. Pages used

NESdev Wiki: DMA (rev. Jan 19, 2026), CPU interrupts (Feb 26, 2024), CPU pinout (Oct 3, 2026), Cycle reference chart (Oct 12, 2026), PPU frame timing (Oct 9, 2026), APU Frame Counter
(Oct 9, 2026), Talk:APU Frame Counter, 2A03, User:Ulfalizer, Visual6502wiki: Interrupt Recognition Stages and Tolerances, Timing of Interrupt Handling, Interrupt Hijacking.
Brad Taylor's "2A03 technical reference" (old, used only for contrast). Breaking NES wiki (local text and pictures): core, clkgen, dma, dpcm, regs, pads, 6502 clock, pads, interrupts, dispatch.
The wiki pages were read through a tool that summarises, so wording is not exact; figures that matter were asked for twice or checked against a test source, except the 2A07 and first-2A03 M2 duty cycles,
which come from one page (its fractions, nanoseconds and pixel figures agree with each other).

Not available (the forum refused every fetch): forums.nesdev.org topics 19483 (2A03 write cycle timing), 10029 (CPU/PPU timing), 8216 (CPU/PPU order), 13993 (M2 on the first 2A03), 20892, 1955 and 14120 (DMA and
interrupts, OAM/DMC tests).
