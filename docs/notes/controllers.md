# Controller ports: $4016/$4017

Get/put and phi1/phi2: see apu-frame-counter.md section 1. Status words as there (measured / die / inferred).

Short names: **[CR wiki]** NESdev Wiki "Controller reading", 25 Apr 2026. **[SC wiki]** "Standard controller". **[Input wiki]** "Input devices". **[DMA wiki]** "DMA".
**[Fiskbit]** "User:Fiskbit". **[Die]** Breaking NES wiki: 2A03 I/O port latch (OUT_Ports, IORegBit), register select, pads. **[AC]** AccuracyCoin README.

## 1. Signals

| Signal | Source | Active |
|---|---|---|
| OUT0 (strobe), OUT1, OUT2 | bits 0-2 of a $4016 write, held in latches | level |
| joypad 1 /OE = controller 1 CLK | any **read** selecting $4016 | low for the whole CPU cycle, phi1 and phi2 (not gated by the clock, die) |
| joypad 2 /OE = controller 2 CLK | any read selecting $4017 | same |

- A write to $4017 is the frame counter's; it does not touch the ports. OUT0 goes to both controllers.
- Selection: core address bits 15-5 = $4000-$401F and bits 4-0 of the pin address = $16 or $17. They differ only in DMA. [Fiskbit], [Die]
- The select includes the core's R/W, so write cycles to $4016 don't clock.

## 2. Strobe timing

The CPU write puts bits 0-2 in a register in phi2 of the write cycle. The OUT pins copy that register only in **phi1 of a put cycle**, i.e. on the get -> put transition.
[Die], [Fiskbit: "OUT pin state only updates on the GET-to-PUT transition, so 1-cycle OUT changes can be missed"]; measured by [AC Controller Strobing 3, 4].

| Write in cycle W | OUT pins change at |
|---|---|
| get | W+1 (phi1) |
| put | W+2 (phi1) |

Consecutive writes (read-modify-write on $4016 writes twice in adjacent cycles):

| First write in | Values (bit 0) | What the controller sees |
|---|---|---|
| get W, second in put W+1 | 1 then 0 | OUT0 high from W+1 to W+3: **strobed** |
| put W, second in get W+1 | 1 then 0 | register already 0 at W+2: **never strobed** |
| get W, second in put W+1 | 0 then 1 | low at W+1, high at W+3 |
| put W, second in get W+1 | 0 then 1 | goes high at W+2 only |

So strobe pulses are always a multiple of 2 CPU cycles long, and a single 2-cycle pulse is enough to latch.
Only bit 0 strobes: $02 doesn't, any odd value does. [AC Controller Strobing 1, 2], measured. After power-on and reset: no source on the latches (die: no reset input drawn); treat OUT = 0 at power-on (assumption).

## 3. The standard controller

- 8-bit parallel-in, serial-out shift register (4021). While OUT0 is high it is loaded continuously; reads give the live state of A and clocks have no effect. [SC wiki], [AC Controller Clocking 2], measured.
- OUT0 low: contents frozen; order A, B, Select, Start, Up, Down, Left, Right.
- The output is presented during the read; the register shifts on the **rising** edge of CLK, i.e. when the read ends. So the first read after the strobe gives A, before any shift. [CR wiki]
- After 8 shifts: official controllers give 1 forever (a 1 is shifted in). Some third-party ones give 0. [SC wiki], [AC Controller Clocking 1]
- Port empty: 0. [SC wiki]
- Data lines are inverted by the console: pressed (line low) reads 1. [CR wiki]
- Famicom controller 2: Select and Start positions read 0; microphone on $4016 bit 2, live, not shifted. Expansion-port pads report on bit 1. [SC wiki]

## 4. Consecutive reads: how many shifts

The edge that shifts is the end of /OE. If the next CPU cycle selects the same port again, /OE stays low with no edge between, and the controller sees **one** clock for the whole run.

| Console | Shift per |
|---|---|
| NES-001, NES-101, AV Famicom (controllers with a plain CLK line from /OE) | run of adjacent read cycles to the same port |
| RF Famicom (HVC-001), Twin Famicom, Famicom Titler | every read cycle, even adjacent ones |

[DMA wiki], [Fiskbit]: NES-001 and AV Famicom confirmed. NES-101 isn't named there; put with the NES (inferred). Both behaviours are accepted by [AC] as success codes 1 (NES / AV) and 2 (Famicom).

- NES type: every read within a run returns the **same** bit; the shift happens at the end of the run. [AC Controller Clocking 4, 5], measured.
- Famicom type: successive reads in a run return successive bits.
- Ends of a run: any cycle that doesn't read that port, including a write, a read of the other port, or a DMA cycle whose pin address low 5 bits differ.
- Where a CPU makes adjacent reads itself: absolute,X read-modify-write forms (official and unofficial, e.g. SLO $4016,X without a page crossing) read the address twice in adjacent cycles, then write it twice: one run of two reads, then two writes to OUT0-2. Plain LDA absolute,X reads twice only when it crosses a page, and then the first read is at another address. STA $4016,X makes one dummy read, then the write.
- Ports are independent: reading $4016 then $4017 in adjacent cycles gives one clock each.

## 5. Bits returned

Bits 7-5 are never driven: open bus = previous value on the data bus, normally $40 of the operand's high byte, so typical values are $40/$41. Measured by [AC Open Bus 6].

| Bit | NES-001 $4016 and $4017 | NES-101 $4016 | NES-101 $4017 | Famicom $4016 | Famicom $4017 |
|---|---|---|---|---|---|
| 0 | controller, 0 if none | controller, 0 if none | (page blank; controller, inferred) | controller 1 | controller 2 |
| 1 | expansion, 0 if none | always 0 | (blank) | expansion, 0 if none | expansion, 0 if none |
| 2 | expansion, 0 if none | **open bus** | always 0 | microphone | expansion, 0 if none |
| 3 | port D3, 0 if none | 0 if none | (blank) | **open bus** | expansion, 0 if none |
| 4 | port D4, 0 if none | 0 if none | (blank) | **open bus** | expansion, 0 if none |
| 5-7 | open bus | open bus | open bus | open bus | open bus |

[CR wiki], fetched three times; the blanks are the page's (or the fetch tool's; I couldn't see the page itself). [Input wiki]: NES controller ports carry D0, D3, D4; Zapper = D3 light, D4 trigger.
- For an emulated NES-001 with only standard pads: value = (open bus & $E0) | bit 0, bits 1-4 zero.
- Unlike $4015, these reads go through the external bus: the byte that results is on both buses and becomes the new open-bus value. (inferred from the external drivers; [AC] treats only $4015 as special)

## 6. What DMA does to reads

A halted CPU keeps repeating its read in every DMA cycle in which the DMA unit isn't itself using the bus (halt, dummy, alignment). Full DMA cycle tables: dma.md. Consequences for LDA $4016 halted on its read cycle:

DMC DMA of 4 cycles (halt, dummy, alignment, get), then the CPU's real read:

| Cycle | Pin address | Port 1 /OE | NES type | Famicom type |
|---|---|---|---|---|
| halt (put) | $4016 | low | run 1 | clock 1 |
| dummy (get) | $4016 | low | run 1 | clock 2 |
| alignment (put) | $4016 | low | run 1 | clock 3 |
| DMC get | sample address | high, unless its low 5 bits are $16 | run 1 ends: **clock 1** | - |
| CPU read (put) | $4016 | low | run 2: returns the 2nd bit, then clock 2 | returns the 4th bit, then clock 4 |

- Extra clocks: NES type **1**, Famicom type **3** (2 if the DMA needs no alignment cycle). [DMA wiki] "1 or 3 extra reads"; [AC DMA + $4016 Read], [AC Controller Clocking 6], measured.
- Effect: one bit of the report is lost (NES), later bits move up, and the last read gets the 1 after the 8 bits: the well-known false Right press. [CR wiki]
- **Sample address with low 5 bits = $16** ($C016, $C036, ...): the pins' low bits plus the core's held $40xx still select $4016, so /OE stays low through the DMC get. NES type: all five cycles are one run, **0 extra clocks**;
  Famicom type: **4 extra**. The controller's bits and the cartridge collide on bits 0-4, and the DMC receives the collided byte. [DMA wiki], [AC Controller Clocking 7], [AC DMC DMA Bus Conflicts].
- **Low 5 bits = $17**: the get cycle reads port 2 instead: 1 extra clock on port 2; port 1 as in the normal case (1 or 3); collided byte. [DMA wiki]
- **Low 5 bits = $15**: the get cycle reads $4015 (clears the frame IRQ flag); port 1 as in the normal case. [DMA wiki], [AC DMC DMA Bus Conflicts 3]
- Core reading $4017: the same with ports exchanged. (inferred)
- Core **not** in $4000-$401F: a DMA address never activates a port, whatever its low bits. Measured by [AC APU Register Activation 4].
- Core in $4000-$401F and OAM DMA running: each OAM get cycle whose low 5 bits are $16/$17 activates that port, in every 32-byte block of the page. [AC APU Register Activation 6]. Whether the controllers actually get clocked by it differs by console: the README accepts both (codes 1: not clocked, 2: clocked).
- **PAL (2A07):** the extra-clock problem doesn't occur. [CR wiki], [DMA wiki]. The mechanism isn't understood; the wiki adds that the CPU still reads on the halt cycle, and that a DMA address of $17 while reading joypad 1 doesn't clock joypad 2.
- Dendy (UA6527P): 2A03-type DMA, so glitches as NTSC (inferred; no source tested joypads there).
- Reads made on the cycle after an OAM DMA, at intervals of an even number of cycles, avoid the DMC's cycles; that is why synchronised read loops are clean. [CR wiki]
- Which of the colliding drivers wins, bit by bit, isn't settled by any page I could read: see dma.md. Bits 5-7 have only the cartridge driving, so they are the sample byte's bits.

Strobe during DMA: the core makes no writes while halted, but a value already in the register still reaches OUT at the next put. (die)

## 7. Test ROM expectations
- read_joy3: count_errors and count_errors_fast (DMC looping at rate 15, 1000 reads, no buttons held) print an X for each corrupted read and have no pass value, but on a 2A03 there must be some; thorough_test places the DMC DMA at 1000 successive timings and checks that at most one of its four reads (about 660 cycles in all, 153 each) is corrupted. A corrupted read with nothing held is nonzero because the 1 after the 8 bits moves in.
- AccuracyCoin "Controller Strobing" 1-4, "Controller Clocking" 1-7, "DMA + $4016 Read" 1, "DMC DMA Bus Conflicts" 1-4, "APU Register Activation" 1-7: each used above.

## 8. Open questions
1. **RF Famicom with a bus conflict at $C016**: 4 extra clocks is the wiki's figure; AC's "DMC DMA Bus Conflicts" prints success code 2 for it. No independent measurement seen.
2. **Controllers clocked by OAM DMA register activation**: both outcomes exist on hardware; which console gives which isn't stated. Experiment: AC's APU Register Activation on each console, note the code.
3. **NES-101**: joypad clock per run or per cycle, and bits of $4017. Experiment: SLO $4016-type double read, compare with reads one apart; read $4017 with bus preset to $FF via an indirect pointer.
4. **OUT latches at power-on and reset**: read $4016 twenty times without ever writing it after power-on, with A held: constant 1 means OUT0 high.
5. **2A07**: what the halted cycles put on the address bus. Experiment on a PAL console: read_joy3 count_errors (expected 0), then the same for $2007 with DMC running.

Not available (fetch refused): forums.nesdev.org t=23543 ("Count Errors Test ROM and some new DMC glitch info"), t=14319.
