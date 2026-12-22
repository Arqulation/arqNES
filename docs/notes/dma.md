# OAM DMA and DMC DMA

Written Dec 22, 2026. Terms (get/put, phi1/phi2) and the tags [M] measured, [C] die circuit, [I] inferred are explained at the top of `apu-dmc.md`.

Cycle letters: **W** = the CPU cycle of the $4014 or $4015 write. **P** = the first cycle in which a DMA tries to halt the CPU. **E** = the put cycle in which the DMC
output unit empties the buffer (so for a reload DMA P = E). **A** = the address the CPU was reading when it was halted.

## Rules in short

1. get and put alternate without exception, before, during and after DMA. DMA does not shift the phase. The start phase at power-on/reset is random. [M: DMA, User:Fiskbit]
2. A DMA halts the CPU only in a CPU **read** cycle. In a write cycle the attempt fails and is repeated the next cycle. At most 3 writes come in a row (interrupt/BRK pushes), 2 for read-modify-write. JSR 2. [M: DMA; JSR from the 6502's cycle order]
3. The halted cycle's read is performed but its result is thrown away; the CPU repeats the same read (same address A, R/W = read) every cycle until released, and the last repeat is the real one. [M]
4. In every DMA cycle in which no DMA unit uses the bus, the bus shows the CPU's repeated read of A, with all its side effects. [M: DMA; C: the address multiplexer's default is the CPU]
5. Memory reads by DMA happen on gets only; OAM writes on puts only. [M]
6. OAM and DMC DMA are independent and run at once. They clash only when both want the bus in the same get; then DMC wins and OAM waits for the next get. [M: DMA; C]
7. The CPU runs again in the first cycle in which neither unit holds it. [C]

## OAM DMA alone

A $4014 write in W: page register := value, low address := 0. The first halt attempt is W+1. [M]

| W is a | W+1 | W+2 | W+3 | ... | last cycle | Total halted |
|---|---|---|---|---|---|---|
| **get** | put: halt (read A) | get: read page:$00 | put: write to $2004 | get/put pairs | W+513 (put): write byte $FF | **513** |
| **put** | get: halt (read A) | put: alignment (read A) | get: read page:$00 | put/get pairs | W+514 (put): write byte $FF | **514** |

- The CPU's own read of A completes in the cycle after the last one (a get in both cases). So after OAM DMA the first CPU cycle is always a get. [M: Controller reading; C]
- General form: halt in H (first read cycle at or after W+1), first OAM read in the first get at or after H+1.
- After STA $4014, W+1 is the next instruction's opcode fetch, so A is that opcode's address. [I]
- Bytes: 256 get/put pairs in ascending address order. Each write goes to $2004 (fixed address, R/W = write), so it uses and increments the PPU's OAMADDR like a CPU write. The transfer starts at
  the present OAMADDR and wraps (AccuracyCoin "Misaligned OAM DMA").
- **Two writes in a row** (INC $4014 and other read-modify-write): the attempt after the first write falls on the second write and fails; the second write replaces the page and
  sets the low address to 0 again. One DMA runs, from the second value, timed from the *second* write. [M: AccuracyCoin INC $4014 codes 2, 3; forum t8751, t14120; C: 513 if the second write is on a get, 514 on a put]
- Any page can be the source, PPU registers and mapper registers included, with their read side effects. For $40xx see "Register activation".

## DMC DMA alone

Steps: halt, dummy, alignment if needed, get. The fetch is in **the first get at or after H+2**, H being the halted cycle. Total = 3 cycles if H is a get, 4 if H is a put. [M: DMA; C]

| H is a | H | H+1 | H+2 | H+3 | Total |
|---|---|---|---|---|---|
| get | halt, read A | (put) dummy, read A | (get) **read sample** | (put) CPU runs, read A | **3** |
| put | halt, read A | (get) dummy, read A | (put) alignment, read A | (get) **read sample**; CPU runs at H+4 | **4** |

When it is first tried:

| Kind | Cause | First attempt P | Undelayed length |
|---|---|---|---|
| Load | $4015 bit 4 set, buffer empty | W on put: **W+3**. W on get: **W+4**. Always a get | 3 |
| Reload | output unit empties the buffer, sample still active | the emptying cycle itself, E. Always a put | 4 |

(If the buffer empties after the enable write but before the enable has come through, the first attempt is W+3/W+4 all the same.) Uncommon consoles: load one APU cycle later, `apu-dmc.md` open question 3.

Delayed by n CPU write cycles starting at P: [M: DMA; AccuracyCoin "DMA Landing on Write" 4 to A; C]

| n | Load: halt in / length | Reload: halt in / length | Reload: fetch at |
|---|---|---|---|
| 0 | P get / 3 | P put / 4 | P+3 |
| 1 | P+1 put / 4 | P+1 get / 3 | P+3 |
| 2 | P+2 get / 3 | P+2 put / 4 | P+5 |
| 3 | P+3 put / 4 | P+3 get / 3 | P+5 |

blargg measured the same over a STA/LDA/STA/STA sequence of 16 cycles: total 20 with the DMA on any read, 19 on each of the three writes (forum t6100, 2010).

## DMC during OAM DMA

A DMC attempt during OAM DMA halts "at once" (the CPU is already stopped on a read). Halt, dummy and alignment cost nothing while OAM goes on using them; only the get is taken,
and OAM then idles in the following put because it writes only what it has just read. Cost 2 cycles. [M; C]

Reload DMA in the middle:

| Cycle | Phase | DMC | OAM | Bus |
|---|---|---|---|---|
| P | put | halt | write byte n | $2004 write |
| P+1 | get | dummy | read byte n+1 | page:n+1 |
| P+2 | put | alignment | write byte n+1 | $2004 write |
| P+3 | get | **read sample** | waits | sample address |
| P+4 | put | done | waits (alignment) | CPU's repeated read of A |
| P+5 | get | | read byte n+2 | page:n+2 |

Start, $4014 write on a put with the DMC attempt on that same cycle (P = W, fails because it is a write):

| W | W+1 get | W+2 put | W+3 get | W+4 put | W+5 get | ... | W+516 |
|---|---|---|---|---|---|---|---|
| write $4014 | both halt, read A | DMC dummy + OAM alignment, read A | sample | OAM alignment, read A | OAM byte 0 | | last write |

Start, $4014 write on a get, DMC attempt on W+1:

| W+1 put | W+2 get | W+3 put | W+4 get | W+5 put | W+6 get | ... | W+515 |
|---|---|---|---|---|---|---|---|
| both halt, read A | OAM byte 0 read, DMC dummy | OAM byte 0 write, DMC alignment | sample | OAM alignment, read A | OAM byte 1 | | last write |

### Full sweep [M: blargg, forum t6100, on a console; C: the circuit model gives the same number in every row]

P relative to the $4014 write W. "Total" = all cycles stolen by both. T+ is blargg's row number in `sprdma_and_dmc_dma` (P = W + T - 5), and Clocks his printed figure (10 + total). The program is `STA $4014`, then `STA $100`.

| P | W phase | T+ (hex) | Total | Added by DMC | Clocks | Why |
|---|---|---|---|---|---|---|
| W-5, W-3, W-1 | get | 00, 02, 04 | 517 | 4 | 527 | separate DMA before the write |
| W-4, W-2 | put | 01, 03 | 518 | 4 | 528 | same |
| W | put | 05 | 516 | 2 | 526 | attempt fails on the write, then shares OAM's start |
| W+1, W+3, ... W+509 | get | 06, 08 ... 202 | 515 | 2 | 525 | overlap |
| W+2, W+4, ... W+510 | put | 07, 09 ... 203 | 516 | 2 | 526 | overlap |
| W+511 | get | 204 | 514 | 1 | 524 | P = second-to-last OAM write; the sample get is the first cycle after OAM's end, so no OAM get is lost |
| W+512 | put | 205 | 515 | 1 | 525 | same |
| W+513 | get | 206 | 516 | 3 | 526 | P = last OAM write; dummy, alignment and get follow the end |
| W+514 | put | 207 | 517 | 3 | 527 | same |
| W+515 | get | 208 | 517 | 4 | 527 | after the end, 2nd cycle of STA $100 (read) |
| W+516 | put | 209 | 518 | 4 | 528 | same |
| W+517 | get | 20A | 516 | 3 | 526 | 4th cycle of STA $100 (write), delayed by 1 |
| W+518 | put | 20B | 517 | 3 | 527 | same |

(P is always a put, so P - W is odd when W is a get.) The wiki's totals are the same: start and middle +2, second-to-last put +1, last put +3.

- Two DMC DMAs inside one OAM DMA (possible at the fast rates) add 2 each. Visual 2A03 showed 516 cycles from the first OAM read to the last write, i.e. 512 + 2*2 (forum t9009, cpow 2012). [C agrees]
- When the tail is DMC only (rows W+511 on), the DMC's leftover idle cycles read A repeatedly.
- **Load DMA with OAM DMA**: the $4015 write must be at least 4 cycles before the $4014 write. `STA $4015` directly followed by `STA $4014`: [C, traced for these notes]
  - $4015 write on a put (cycle X): load halts at X+3, on the third cycle of STA $4014, takes X+3..X+5; the $4014 write follows at X+7. No overlap; costs 3.
  - $4015 write on a get: the first attempt X+4 is the $4014 write itself (on a get), so it fails; it halts at X+5 together with OAM: OAM reads and writes byte 0 (X+6, X+7), sample at X+8, idle X+9. Total 515.

Old forum statements that OAM has priority and DMC reads whatever OAM has on the bus (Kevtris via jwdonal, t6100, 2010) are contradicted by the later measurements and by the circuit.

## Aborted DMA (1 cycle)

The DMC can halt the CPU and then find its reader has been switched off. The CPU loses 1 cycle (one extra read of A), nothing is fetched, the buffer stays empty. [M: DMA]

Rule: [C, matches all measured cases] the reader's enable drops at the start of a get, call it K.
- A halt that succeeded in the put K-1 is cancelled: 1 cycle, then the CPU runs in K.
- A halt attempt that has not succeeded by K-1 (because K-1 was a write, or the attempt would come later) never happens.
- A halt that succeeded in K-2 or earlier runs to the end and fetches normally.

K for an **explicit** stop ($00 to $4015 in cycle W): W+3 if W is a put, W+4 if W is a get.
K for an **implicit** stop (last byte fetched in get G, no loop): bit 4 clears at G+1 on a 2A03, so K = G+4 (G+6 on the clones that clear it at G+3).

### Explicit stop against a reload due at P (put) [M for the 1-cycle rows, C for all]

| $00 written in | P is a read | P is a write (1) | P, P+1 writes |
|---|---|---|---|
| P-5 (get), P-4 (put) or earlier | no DMA | no DMA | no DMA |
| **P-3 (get), P-2 (put)** | **aborted: 1 cycle at P** | **no DMA at all** | no DMA |
| P-1 (get) | full DMA, 4 cycles | halt P+1, full, 3 cycles (needs a read-modify-write) | (halt P+2, aborted, 1 cycle; no 6502 instruction writes $4015 and then twice more) |
| P (put, so P itself is the write) | | halt P+1, full, 3 cycles | halt P+2, aborted, 1 cycle (read-modify-write on $4015 whose first write is in P) |
| P+1 or later | full DMA | full DMA | full DMA |

"The 2nd or 3rd CPU cycle before the halt attempt" ("DMA") = P-2, P-3. A write that delays the halt removes the aborted DMA: measured ("DMA"; AccuracyCoin "Implicit DMA Abort" code 3: "The 1-cycle DMA should not get delayed by a write cycle, rather it just shouldn't occur").

| Cycle | Phase | Explicit abort |
|---|---|---|
| P-3 or P-2 | get or put | CPU writes $00 to $4015 |
| P-1 | get | CPU runs |
| P | put | halted, read A (thrown away) |
| P+1 | get | CPU runs, read A |

### Implicit stop: a 1-byte, non-looping sample started with the buffer empty, just before the output unit wants a byte

E = the put in which the output unit takes a byte. W = the $10 write to $4015. Only a 1-byte sample can do this, because longer ones end through a reload that has just begun after E. [M: DMA]

| W | Load DMA (undelayed) | Bit 4 clears | At E | Result on official 2A03 | Tag |
|---|---|---|---|---|---|
| E-11 (get), E-10 (put) or earlier | E-7..E-5 | E-4 | byte moves to the shifter | nothing more (reader off before E) | C; M by implication |
| **E-9 (get), E-8 (put)** | E-5..E-3 | E-2 | byte moves, buffer empty | **aborted reload: 1 cycle at E**; none if E is a CPU write | M |
| **E-7 (get), E-6 (put)** | E-3..E-1 | E | byte arrives in the last get | depends on the chip, next section | M |
| E-5 (get) or later | E-1..E+1 or later | E+2 or later | buffer was empty: silence for 8 more clocks | byte waits in the buffer to E + 8 periods, no reload | C |

Implicit abort, cycle by cycle (W = E-9 or E-8): E-7, E-6 CPU runs; E-5 get halt; E-4 put dummy; E-3 get sample; E-2 put CPU runs; E-1 get CPU runs; E put halted (read of the CPU's current address, thrown away); E+1 CPU runs. [M: DMA example table]

If the loop flag is set there is no stop: E always starts an ordinary 4-cycle reload in the first two rows (AccuracyCoin "Implicit DMA Abort" code 4 tests the looping case). [M/C]

In K terms: G = E-3, bit 4 clears in put E-2, K = G+4 = E+1. The halt in E = K-1 is cancelled. That is the same as an explicit $00 write in P-2.

### Byte arriving at the last moment (W = E-7 or E-6)

The sample get is in E-1 and the output unit asks for a byte in E.

| Chip | Behaviour | Tag |
|---|---|---|
| RP2A03H, and RP2A03G made from some time in 1990 | "Unexpected DMA": the byte goes straight to the shifter in E, the buffer is empty again, bit 4 clears in the same cycle E but too late to stop the reload. A 4-cycle reload runs at E..E+3 from the **same address** (counters have been reloaded). The CPU is stopped 3 + 4 = 7 cycles without a gap. The second copy of the byte plays after the first. | M |
| Earlier RP2A03 (letterless, early G) | No unexpected DMA (M). By the circuit the byte misses E: the output unit goes silent for 8 more clocks and takes it at E + 8 periods; no reload follows because the sample is over. | M for the absence, C for the rest |
| UA6527P (and probably other clones whose bit 4 clears one APU cycle later) | Both bugs exist, each with W 2 cycles earlier: aborted at W = E-11/E-10, unexpected at W = E-9/E-8 (load E-5..E-3, a gap of two running cycles, then 4 cycles at E). W = E-7/E-6: byte misses E. | M ("DMA", "CPU variants"); C reproduces it exactly |
| 2A07 | not known | |

Unexpected DMA, late 2A03 (from the wiki's table):

| E-3 get | E-2 put | E-1 get | E put | E+1 get | E+2 put | E+3 get | E+4 put |
|---|---|---|---|---|---|---|---|
| halt, read A | dummy, read A | sample at B | halt, read A | dummy, read A | alignment, read A | sample at B again | CPU runs, bit 4 stays 0 |

- The second fetch is again a "last byte", so bit 4 is cleared again and the IRQ flag is set again (if enabled) at E+4. [C] That matters only if the program cleared the flag in between, which it cannot (the CPU is halted).
- If the load is delayed by a write so that its get lands elsewhere, use the position of the get G, not of W: G = E-3 aborts, G = E-1 is this case.
- On late chips a looping or longer sample whose first byte arrives in E-1 should also pass straight through and reload at E, with the next address. [C, not measured]
- AccuracyCoin "Implicit DMA Abort" accepts both: success 1 = mid-1990 or later CPU, 2 = earlier CPU. The ROM is written for an RP2A03G.

### Aborts and OAM DMA

An aborted DMC DMA never takes the bus, so it costs nothing while OAM holds the CPU; OAM timing is unchanged. [C] A program can get there only by a $4014 write in E-1 (OAM halt in E, 513 cycles in all, the abort absorbed). With $4014 written in E, that write also removes the abort.

## Extra reads: what the halted CPU does to registers

Number of bus reads of A for one CPU read hit by a DMC DMA:

| | Reads of A before the sample get | Sample get | Final read of A | Total A reads |
|---|---|---|---|---|
| 4-cycle DMA | 3 (put, get, put) | 1 | 1 | 4 |
| 3-cycle DMA | 2 (get, put) | 1 | 1 | 3 |
| Aborted | 1 | none | 1, directly after | 2 |

| Register | Effect on a 2A03 | Source |
|---|---|---|
| $2002 | First repeat clears the vblank flag and the address latch, so the value the CPU finally gets has vblank = 0 | DMA; AccuracyCoin "DMA + $2002 Read" |
| $2007 | Each repeat is a PPU read: VRAM address and buffer advance. 3 repeats, but measured 2 or 3 extra depending on the CPU-PPU alignment (reads in consecutive cycles can merge in the PPU) | dmc_dma_during_read4 `dma_2007_read`: row with the DMA prints 33 44 or 44 55 instead of 11 22 |
| $2007 write | No effect; the DMA waits for the write | `dma_2007_write` |
| $4015 | First repeat clears the frame IRQ flag, so the CPU reads bit 6 = 0. DMC flag unaffected by reads | DMA; AccuracyCoin "DMA + $4015 Read" |
| $4016/$4017 | see below | |

Joypads: the 2A03 has a read strobe line for each port, low during the whole of every cycle that reads it. Consecutive cycles keep it low without a pulse between. [M: DMA; C: no phi1 gating on /R4016, /R4017, unlike the write strobes]

| Console | Clocks the pad sees | 4-cycle DMA on LDA $4016 | 3-cycle | Aborted |
|---|---|---|---|---|
| NES-001, AV Famicom | one per unbroken run of reads | 2 (1 extra) | 2 (1 extra) | 1 (none extra) [I] |
| RF Famicom, Twin Famicom, Famicom Titler | one per read cycle (extra logic gates the strobe with the clock) | 4 (3 extra) | 3 (2 extra) | 2 (1 extra) [I] |

`dma_4016_read` confirms one lost bit on an NES: 08 08 07 08 08. The CPU gets the value of the last read. AccuracyCoin "Controller Clocking" code 4: double-reading $4016 in consecutive cycles clocks once on an NES.

OAM DMA repeats reads too, but A is then the opcode after the $4014 write, so registers are hit only if the CPU is executing from a register area. [M/I]

## Register activation: DMA address meets the halted CPU's address

Decoding inside the chip: [M: DMA, User:Fiskbit; C: Breaking NES regs.md, RegPredecode and RegSel]
- **"Is it $4000-$401F?"** looks at bits 15-5 of the **6502 core's** address (A while halted) and the core's R/W.
- **"Which register?"** looks at bits 4-0 of the **chip's address bus** (after the multiplexer: CPU, OAM or DMC address).

So, while the CPU is halted on a read from $4000-$401F, *every* DMA access whose low five bits match a readable register reads that register, whatever its upper bits. If A is outside $4000-$401F, no DMA access can read a register, $4015-$4017 included. Write registers can't be hit (the core is reading).

| DMA address low 5 bits | On the DMA cycle |
|---|---|
| $15 | $4015 is read. The chip cuts its internal data bus off from the pins and puts the status on the internal bus. The DMA takes the **status value**; memory's byte stays outside. Frame IRQ flag cleared as by any $4015 read |
| $16 | /OE of port 1 low as well as the memory being read: both drive the external bus. Bus conflict |
| $17 | same with port 2 |
| other ($18-$1A only with the test pin) | plain memory read |
| OAM's $2004 write (low bits $04) | no readable register, no effect |

Cases for a 4-cycle DMC DMA on LDA $4016 (sample address in the get; extra reads beyond the normal one): [M: DMA]

| Sample address | Cycles P, P+1, P+2 | P+3 (get) | P+4 | Extra clocks, NES / RF Famicom |
|---|---|---|---|---|
| no match | $4016 | sample | $4016 | pad 1: 1 / 3 |
| $xx16-type | $4016 | sample + $4016 | $4016 | pad 1: **0** / 4 |
| $xx17-type | $4016 | sample + $4017 | $4016 | pad 1: 1 / 3; pad 2: 1 / 1 |
| $xx15-type | $4016 | $4015 internally | $4016 | pad 1: 1 / 3; sample byte = $4015 value; frame IRQ flag cleared |

("$xx16-type" = low five bits $16: $C016, $C036, $C056 ...)

Value in a $4016/$4017 conflict: bits the port does not drive (5-7 always, others by console, see `controllers.md`) come from the memory byte. For the bits both drive, no source says what wins. (AccuracyCoin "DMC DMA Bus Conflicts" codes 2 and 4 check this; code 4 says the open-bus bits differ by console.) Open question 1.

**OAM DMA** and registers: [M: AccuracyCoin "APU Register Activation" 4, 6; User:Fiskbit]
- Page $40, CPU not executing from $4000-$401F: registers do not answer. Every read of $4000-$40FF from the unmapped area gives open bus. The bus then holds the last byte transferred, so all bytes come out equal to what was on the bus at the start: the opcode at A, read in the halt/alignment cycle. [I for the 2A03; that value is M on the 2A07]
- CPU halted with A in $4000-$401F (executing from open bus): the registers appear at every address of the source page with low bits $15, $16, $17, i.e. eight mirrors per page, for **any** page. $15 gives the status byte, $16/$17 clock the pads and conflict with whatever the page holds.
- $16 is read in a get, $2004 written in the put, $17 in the next get: the strobes are separated, so each counts as one clock. Success codes 1/2 of that AccuracyCoin test show that both "controllers clocked" and "not clocked" are seen on real consoles.

## The data buses

- Internal bus: core, registers, OAM buffer, DMC buffer. External bus: pins. They are joined directly except while $4015 is read (or test registers), when the pins are cut off. [C: pads.md, RWDecode; M: User:Fiskbit]
- A $4015 read therefore leaves the external bus's last value unchanged. (AccuracyCoin "Internal Data Bus" 3)
- The DMC's sample byte passes over both buses, and stays on the external bus as the open-bus value for the cycle after: `LDA $4000` halted by a DMC DMA reads the sample byte. (AccuracyCoin "DMA + Open Bus" 2) But the halted CPU's repeated reads of an open-bus address in cycles P..P+2 only see the older value.
- If the halted read is of $4015, bit 5 of the CPU's result is the bit left on the internal bus, by this reasoning bit 5 of the sample byte. [I]
- With a $xx15 conflict the fetched byte is on the external bus only; the internal bus has the status value. AccuracyCoin "Internal Data Bus" 2 words it as "The DMC DMA Bus Conflict with $4015 cannot affect the internal data bus". I read it this way, but the sentence is not clear. Open question 2.
- After OAM DMA both buses hold byte $FF of the page, until the CPU's next read (or the DMC's).

## Interrupts and other CPU state during DMA

- The interrupt inputs are watched in every halted cycle as usual. The CPU decides at the *last* repeat of the halted cycle, so an IRQ or NMI at any time during a DMA counts as having arrived in the halted cycle. [M: cpu_interrupts_v2 `4-irq_and_dma`: with STA $4014 followed by NOP, IRQs at +11 to +526, 516 values in a row = 2 NOP cycles + 514 DMA cycles, all give the interrupt right after that NOP]
- NMI is an edge and is remembered. The IRQ is a level: if it goes away before the last repeat, it is not seen. [I; e.g. a $4015 read repeated by DMA clears the frame IRQ]
- SHA, SHX, SHY, SHS store a different value or address if RDY goes low "2 cycles before the write cycle" (AccuracyCoin unofficial-instruction codes 7 to C). The README does not give the result.
- The APU, both DMA units' counters and the DMC timer run on during DMA.

## PAL (2A07)

| Item | 2A07 | Source |
|---|---|---|
| Cycle counts, get/put scheme, OAM and DMC DMA lengths | No source reports a difference; no separate PAL measurement found either. Take them as the same | DMA says nothing |
| Extra register reads by DMC DMA | "Fixed": no lost joypad bits, no extra $2007 reads; "the mechanism is not yet understood" | DMA, Controller reading, CPU variants |
| Does the halted core still read? | Yes, at least in the halting cycle. OAM DMA from page $40 copies the opcode of the instruction after the $4014 write | DMA [M] |
| Later no-operation cycles | Unknown. The wiki suspects another address (perhaps the DMA's) is on the bus | DMA |
| Registers activated by DMA when A is outside $4000-$401F | No, as on NTSC | DMA [M] |
| DMA low bits matching the *other* joypad | Does not clock the other pad, unlike NTSC | DMA [M] |
| Aborted / unexpected DMA | Not known | DMA |
| Pin 30 | drives the core's RDY directly | CPU variants; Breaking NES core.md |

If the DMA's address is on the bus from the halt cycle's end on, all three PAL facts would follow: pads get one clock from the halt cycle and one from the final read. That would still lose a bit, so "fixed" needs either no strobe in the halt cycle or none in the final read. No source settles it. [I]

Dendy-type clones: follow their CPU. UA6527P: aborted/unexpected DMA as in the table above; TA-03NP1 "possibly fixed DPCM problems?" (CPU variants).

## Open questions

1. Value of the driven bits in a $4016/$4017 conflict. Test: AccuracyCoin "DMC DMA Bus Conflicts" with candidate rules (AND, OR, pad wins, memory wins) in turn; on a console, a sample full of $00 and of $FF at addresses $xx16.
2. What bit 5 and later open-bus reads see after a $xx15 conflict or a DMA on LDA $4015. Test: AccuracyCoin "Internal Data Bus" 2; or a DMC DMA with sample byte $20 against $00 landing on LDA $4015.
3. Early 2A03 with the get in E-1: is the byte really held until E + 8 periods? Test: 1-byte sample at W = E-7, then watch when a following $10 write gets its DMA (at once if the buffer is empty, late if it is full).
4. Longer or looping samples with the first byte in E-1 on a late 2A03: 7 cycles in a row? Test: same with $4013 = 1, or AccuracyCoin "Implicit DMA Abort" 4.
5. The load DMA one APU cycle later on some consoles (`apu-dmc.md`, 3).
6. 2A07: every row marked unknown. Test: dmc_dma_during_read4 and AccuracyCoin's DMA page on a PAL console (AccuracyCoin is built for NTSC, some tests will skip).
7. RF Famicom extra clocks for the 3-cycle and aborted DMAs (derived from "one per read cycle", not separately measured).
8. The result of SHA/SHX/SHY/SHS with a DMA just before the write.

## Sources used and disagreements

NESdev Wiki "DMA" (main source, read in several passes), "CPU variants", "Controller reading", "APU DMC", "Errata", "2A03", "User:Fiskbit". Talk:DMA does not exist or refuses the fetch. Forum archive t6100 (blargg's tables, 2010), t7547, t8751, t8978, t9009, t14120.
Breaking NES dma.md, dpcm.md, regs.md, pads.md, core.md with diagrams, run as a half-cycle model. Tests: dmc_dma_during_read4, cpu_interrupts_v2 4-irq_and_dma, sprdma_and_dmc_dma (no source in the folder; figures from t6100), AccuracyCoin README.
Not reachable: forums.nesdev.org t23543, t25289, t25574, t22780, t1955.

| Point | Source A | Source B | Taken |
|---|---|---|---|
| End of sample | Breaking NES diagram: put G+3 | wiki, official chips: put G+1; clones G+3 | G+1 for 2A03, G+3 for the named clones |
| Which byte arrival the output unit still catches | Breaking NES diagram: get E-3 at the latest | wiki: E-1 works on late G and H | by chip revision |
| DMC DMA length | APU DMC: "1-4 cycles"; apu_ref: 4 | DMA: 3 or 4, 1 when aborted, +1/+2/+3 with OAM | DMA |
| Lost joypad bits on NES | early posts: 3 | measured: 1 | 1 (NES), 3 (RF Famicom) |
| Priority | Kevtris 2010: OAM first | wiki, circuit, Visual 2A03: DMC first | DMC first |
