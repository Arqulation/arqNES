/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"
#include "boards/board.h"
#include "par.h"

// The 2A03's 6502: every access is a CPU cycle. An interrupt is taken after an instruction whose
// second-to-last cycle saw it.

enum { FLAG_C = 1, FLAG_Z = 2, FLAG_I = 4, FLAG_D = 8, FLAG_B = 16, FLAG_U = 32, FLAG_V = 64, FLAG_N = 128 };

// The half-dot PPU through lag master clocks: a dot's full step on its first clock, the half step on its third.
// Compiled on its own with all it calls inside, so how fast it is doesn't hang on the size of the fast PPU's code.
static __attribute__((noinline, flatten)) void exactCatchUp(struct NES* nes, int lag) {
	uint64_t clock = nes->ppuTick;
	int phase = nes->ppuClock, cpuPhase = nes->ppuCpuClock;
	int const period = nes->ppuPeriod, cpuPeriod = nes->cpuPeriod;
	nes->ppuTick += lag;
	while (lag > 0) {
		// On to the next step, or as far as the lag goes
		bool const half = phase <= 2;
		int ahead = (half ? 2 : period) - phase;
		bool const step = ahead < lag;
		ahead = step ? ahead : lag;
		lag -= ahead;
		clock += ahead;
		phase += ahead;
		cpuPhase += ahead;
		while (cpuPhase >= cpuPeriod) {
			cpuPhase -= cpuPeriod;
		}
		if (step) {
			nes->ppuCpuClock = cpuPhase;
			if (half) {
				nes->ppuClock = 2;
				ppuHalfStep(nes);
			} else {
				nes->ppuClock = phase = 0;
				nes->ppu.dotTick = clock;
				ppuStep(nes);
			}
			lag--;
			clock++;
			phase++;
			cpuPhase = cpuPhase + 1 == cpuPeriod ? 0 : cpuPhase + 1;
		}
	}
	nes->ppuClock = phase;
	nes->ppuCpuClock = cpuPhase;
}

// Runs the PPU through the master clocks the CPU has passed.
static void ppuCatchUp(struct NES* nes) {
	int lag = nes->ppuLag;
	if (lag <= 0) {
		return;
	}
	nes->ppuLag = 0;
	if (!nes->exactPpu) {
		// Whole dots only: the fast PPU has no half steps
		int c = nes->ppuClock, period = nes->ppuPeriod;
		int dots = (lag + c - 1) / period;
		nes->ppu.dotTick = nes->ppuTick + (c ? period - c : period) - period;
		nes->ppuTick += lag;
		nes->ppuClock = dots ? (lag + c - 1) % period + 1 : c + lag;
		nes->ppuCpuClock = (nes->ppuCpuClock + lag) % nes->cpuPeriod;
		fastRun(nes, dots);
		nes->ppuQuietTicks = ppuQuietDots(nes) * period;
		nes->mapperQuietTicks = nes->board->irqQuietDots ? nes->board->irqQuietDots(nes) * period : 1 << 30;
		return;
	}
	exactCatchUp(nes, lag);
	nes->ppuQuietTicks = ppuQuietDots(nes) * nes->ppuPeriod;
	nes->mapperQuietTicks = nes->board->irqQuietDots ? nes->board->irqQuietDots(nes) * nes->ppuPeriod : 1 << 30;
}

// Runs the APU through the cycles the CPU has passed
static inline void apuCatchUp(struct NES* nes) {
	if (nes->apuPending) {
		apuRun(nes, nes->apuPending);
		nes->apuPending = 0;
	}
	nes->apuQuiet = apuQuietCycles(nes);
}

void nesApuSync(struct NES* nes) {
	apuCatchUp(nes);
}

// The APU and the board's clock in a fast-mode cycle: on every third
static inline bool fastSlot(struct NES* nes) {
	bool slot = nes->cpuThird == 0;
	nes->cpuThird = nes->cpuThird == 2 ? 0 : nes->cpuThird + 1;
	return slot;
}

// The APU and board clocks in the next n fast-mode CPU cycles: every third
static __attribute__((noinline)) int fastSlots(struct NES* nes, int n) {
	int t = nes->cpuThird;
	nes->cpuThird = (t + n) % 3;
	return (t + n + 2) / 3 - (t + 2) / 3;
}

// Runs the board through the CPU cycles passed, for a board with cpuCycles
static void boardCatchUp(struct NES* nes) {
	if (nes->boardPending) {
		nes->board->cpuCycles(nes, nes->boardPending);
		nes->boardPending = 0;
	}
	int quiet = nes->board->cpuQuiet(nes);
	nes->boardQuiet = (uint16_t) (quiet < 0 ? 0 : quiet < 0xFFFE ? quiet : 0xFFFE);
}

void nesBoardSync(struct NES* nes) {
	if (nes->board->cpuCycles) {
		boardCatchUp(nes);
	}
}

void nesPpuSync(struct NES* nes) {
	ppuCatchUp(nes);
}

// Runs the PPU a few master clocks past the CPU, to where a register access lands
void nesPpuSyncAhead(struct NES* nes, int clocks) {
	nes->ppuLag += clocks;
	ppuCatchUp(nes);
	nes->ppuLag = -clocks;
}

// Master clocks from a cycle's access to where the CPU's NMI input counts, and its IRQ input. The chip takes
// both at phi2's end, about 2.5 clocks on. The PPU's address lines, which the MMC3 counts, come later here
// than its NMI output, so the IRQ has a later clock of its own (mmc3_test_2's 4-scanline_timing).
enum { NMI_CLOCK = 3, IRQ_CLOCK = 8 };
// And to M2's rise
enum { M2_CLOCK = 7 };

// The board's and the APU's cycle, for a CPU cycle that has one
static inline void chipCycle(struct NES* nes) {
	if (__builtin_expect(nes->overclockTicks > 0, 0)) {
		// Extra time: both stand still
		nes->overclockTicks = nes->overclockTicks > nes->cpuPeriod ? nes->overclockTicks - nes->cpuPeriod : 0;
		return;
	}
	if (__builtin_expect(nes->slowCycles, 0)) {
		if (nes->cpuFast && !fastSlot(nes)) {
			return;
		}
		if (nes->board->cpuCycle) {
			nes->board->cpuCycle(nes);
		}
	}
	if (++nes->apuPending > nes->apuQuiet || nes->exactTiming) {
		apuCatchUp(nes);
	}
	if (nes->board->cpuCycles && (++nes->boardPending > nes->boardQuiet || nes->exactTiming)) {
		boardCatchUp(nes);
	}
}

// The CPU's interrupt inputs sampled, each with the PPU at the same clock
static inline void sampleNmi(struct NES* nes) {
	struct Cpu* cpu = &nes->cpu;
	if (nes->ppuLag >= nes->ppuQuietTicks || nes->ppuEveryCycle) {
		ppuCatchUp(nes);
	}
	bool const nmi = ppuNmiOutput(nes);
	cpu->prevNeedNmi = cpu->needNmi;
	cpu->needNmi |= nmi && !cpu->nmiSampled;
	cpu->nmiSampled = nmi;
}

static inline void sampleIrq(struct NES* nes) {
	struct Cpu* cpu = &nes->cpu;
	if (nes->ppuLag >= nes->mapperQuietTicks || nes->ppuEveryCycle) {
		ppuCatchUp(nes);
	}
	cpu->prevRunIrq = cpu->runIrq;
	cpu->runIrq = cpu->irqLine && !(cpu->p & FLAG_I);
}

// A fast-mode cycle has only 4 clocks
static inline int irqClock(const struct NES* nes) {
	return nes->cpuPeriod < IRQ_CLOCK ? nes->cpuPeriod : IRQ_CLOCK;
}

// What falls on the clock the cycle has just come to
static void clockEvents(struct NES* nes) {
	if (nes->cpuClock == NMI_CLOCK) {
		sampleNmi(nes);
	}
	if (nes->cpuClock == irqClock(nes)) {
		chipCycle(nes);
		sampleIrq(nes);
	}
	if (nes->board->m2Rise && nes->cpuClock == (nes->cpuPeriod < M2_CLOCK ? nes->cpuPeriod : M2_CLOCK)) {
		nes->board->m2Rise(nes);
	}
}

void nesTick(struct NES* nes) {
	if (nes->cpuClock == nes->cpuPeriod) {
		// A fast-mode cycle is over sooner than a register access: the PPU alone goes on to where it lands
		nesPpuSyncAhead(nes, 1 - nes->ppuLag);
		return;
	}
	nes->masterClock++;
	nes->cpuClock++;
	nes->ppuLag++;
	ppuCatchUp(nes);
	clockEvents(nes);
}

// Passes clocks of the cycle on which nothing falls
static inline void passClocks(struct NES* nes, int clocks) {
	nes->masterClock += clocks;
	nes->cpuClock += clocks;
	nes->ppuLag += clocks;
}

// A VT369's fast mode, switched at the start of a cycle, which runs at the new speed. NTSC only: the
// other regions' cycles don't divide by three.
void nesSetCpuFast(struct NES* nes, bool fast) {
	if (nes->cpuFast == fast || nes->region != REGION_NTSC || nes->cpuClock > 4) {
		return;
	}
	ppuCatchUp(nes);
	nes->cpuFast = fast;
	nes->cpuThird = 0;
	nes->cpuPeriod = fast ? 4 : 12;
	nes->ppuCpuClock %= nes->cpuPeriod;
	nes->slowCycles = nes->ppuEveryCycle || nes->board->cpuCycle || nes->exactTiming || fast;
}

// The master clocks the PPU can be behind at the end of a cycle before the next cycle's samples could find its
// NMI output or the board's IRQ changed
static inline int ppuMargin(const struct NES* nes) {
	int const nmi = nes->ppuQuietTicks - NMI_CLOCK, irq = nes->mapperQuietTicks - IRQ_CLOCK;
	return nmi < irq ? nmi : irq;
}

// How many cycles from here on can go uncounted: the quiet budget, granted. An NMI or IRQ under way, a line
// that has moved since it was sampled or a clock to be stepped leaves none; otherwise the next thing the
// PPU, the APU or the board could do sets it. The APU grants no cycle with a DMA waiting.
static inline void quietAhead(struct NES* nes) {
	struct Cpu* cpu = &nes->cpu;
	nes->quietBudget = nes->quietGranted = 0;
	if ((cpu->needNmi | cpu->prevNeedNmi | cpu->runIrq | cpu->prevRunIrq) || (cpu->irqLine && !(cpu->p & FLAG_I)) ||
		nes->overclockTicks > 0 ||
		__builtin_expect(nes->slowCycles && (nes->ppuEveryCycle || nes->exactTiming || nes->board->cpuCycle), 0) ||
		ppuNmiOutput(nes) != cpu->nmiSampled) {
		return;
	}
	int n = nes->apuQuiet - nes->apuPending;
	int const board = nes->boardQuiet - nes->boardPending;
	n = board < n ? board : n;
	int const clocks = ppuMargin(nes) - nes->ppuLag;
	if (n <= 0 || clocks <= 0) {
		return;
	}
	// The last cycle's samples still come before the margin's end
	int const ppu = nes->cpuPeriod == 12 ? (clocks - 1) / 12 + 1 : (clocks - 1) / nes->cpuPeriod + 1;
	n = ppu < n ? ppu : n;
	nes->quietBudget = nes->quietGranted = n < 0xFFFF ? n : 0xFFFF;
}

// Brings the clocks up to the quiet cycles run so far
static inline __attribute__((always_inline)) void quietSettle(struct NES* nes) {
	int n = nes->quietGranted - nes->quietBudget;
	if (n > 0) {
		int period = nes->cpuPeriod;
		nes->slotTick = nes->masterClock + (uint64_t) (n - 1) * period;
		nes->masterClock += (uint64_t) n * period;
		nes->ppuLag += n * period;
		int slots = __builtin_expect(nes->cpuFast, 0) ? fastSlots(nes, n) : n;
		nes->apuPending += slots;
		if (nes->board->cpuCycles) {
			nes->boardPending += slots;
		}
		nes->cpu.cycles += n;
	}
	nes->quietGranted = nes->quietBudget;
}

// Brings the clocks up to the quiet cycles run before the budget stood at mark
static inline void quietSettleTo(struct NES* nes, int mark) {
	int n = nes->quietGranted - mark;
	if (n > 0) {
		int period = nes->cpuPeriod;
		nes->slotTick = nes->masterClock + (uint64_t) (n - 1) * period;
		nes->masterClock += (uint64_t) n * period;
		nes->ppuLag += n * period;
		int slots = __builtin_expect(nes->cpuFast, 0) ? fastSlots(nes, n) : n;
		nes->apuPending += slots;
		if (nes->board->cpuCycles) {
			nes->boardPending += slots;
		}
		nes->cpu.cycles += n;
		nes->quietGranted = mark;
	}
}

static inline void quietEnd(struct NES* nes) {
	quietSettle(nes);
	nes->quietBudget = nes->quietGranted = 0;
}

// The rest of a CPU cycle, clock by clock where something may fall
static __attribute__((noinline)) void endCycleStepped(struct NES* nes) {
	if (__builtin_expect(nes->exactTiming || nes->board->m2Rise, 0)) {
		while (nes->cpuClock < nes->cpuPeriod) {
			nesTick(nes);
		}
		return;
	}
	int const from = nes->cpuClock;
	if (from < NMI_CLOCK) {
		passClocks(nes, NMI_CLOCK - nes->cpuClock);
		sampleNmi(nes);
	}
	int const irqAt = irqClock(nes);
	if (from < irqAt) {
		passClocks(nes, irqAt - nes->cpuClock);
		// The board's cycle comes after the PPU's clocks up to here, where they could reach it
		if (nes->ppuLag >= nes->mapperQuietTicks) {
			ppuCatchUp(nes);
		}
		chipCycle(nes);
		sampleIrq(nes);
	}
	passClocks(nes, nes->cpuPeriod - nes->cpuClock);
}

// The rest of a CPU cycle, after its access. Nearly always the PPU, the APU and the board are quiet to its end,
// and the NMI input is as it was: then the cycle is only counted.
static inline void endCycle(struct NES* nes) {
	struct Cpu* cpu = &nes->cpu;
	if (__builtin_expect((nes->cpuClock | nes->slowCycles | nes->overclockTicks) != 0 || nes->ppuLag >= ppuMargin(nes) ||
		nes->apuPending >= nes->apuQuiet || nes->boardPending >= nes->boardQuiet || ppuNmiOutput(nes) != cpu->nmiSampled, 0)) {
		endCycleStepped(nes);
		return;
	}
	nes->apuPending++;
	nes->boardPending += nes->board->cpuCycles != NULL;
	cpu->prevNeedNmi = cpu->needNmi;
	cpu->prevRunIrq = cpu->runIrq;
	cpu->runIrq = cpu->irqLine && !(cpu->p & FLAG_I);
	nes->cpuClock = nes->cpuPeriod;
	nes->masterClock += nes->cpuPeriod;
	nes->ppuLag += nes->cpuPeriod;
}

// The start of a CPU cycle, up to its access. After power-on a cycle without one comes first, and a
// loaded state may be partway through one.
static inline void startCycle(struct NES* nes) {
	if (__builtin_expect(nes->cpuClock < nes->cpuPeriod, 0)) {
		endCycleStepped(nes);
	}
	nes->cpuClock = 0;
	nes->slotTick = nes->masterClock;
	nes->cpu.cycles++;
}

// The DMC's reader wants a byte as long as it's on and its buffer is empty
static inline bool sampleWanted(const struct NES* nes) {
	return nes->apu.dmc.reading && !nes->apu.dmc.full;
}

// Whether the cycle that has just started is a get, one a DMA can read in; the next is a put. The halves are
// the APU's. In extra time, where that stands still, they go on alternating as many as are left before it
// moves again: the extra time is an even number of cycles (nesOverclockPoint()), so they meet at both its
// ends. In fast mode they go by the CPU's own cycles, three to one of the APU's.
static inline bool getCycle(const struct NES* nes) {
	if (__builtin_expect(nes->cpuFast, 0)) {
		return nes->cpu.cycles & 1;
	}
	int const extra = __builtin_expect(nes->overclockTicks > 0, 0) ? (nes->overclockTicks - 1) / nes->cpuPeriod + 1 : 0;
	return ((unsigned) nes->apu.cycles + (unsigned) nes->apuPending + (unsigned) extra) & 1;
}

// The DMA units from the read that halts the CPU until neither holds it (NESdev Wiki, DMA). Each is
// halted for a cycle first. Then the sprite unit reads in gets and writes in puts; the sample unit lets
// a cycle pass and reads in the first get after it, which the sprite unit then goes without.
static __attribute__((noinline)) void dmaTransfer(struct NES* nes) {
	struct Dma* dma = &nes->dma;
	struct Dmc* dmc = &nes->apu.dmc;
	uint16_t const held = nes->cpu.addressBus;
	enum { UNIT_OFF, UNIT_HALTING, UNIT_READY } sprite = UNIT_OFF, sample = UNIT_OFF;
	bool sampleCommitted = false;
	int spriteCount = 0;
	bool spriteHolds = false;
	uint8_t spriteByte = 0;
	for (;;) {
		// What each unit does with the coming cycle
		if (sample == UNIT_OFF) {
			sample = sampleWanted(nes) ? UNIT_HALTING : UNIT_OFF;
			sampleCommitted = false;
		} else if (!sampleCommitted) {
			// Switched off just after it halted the CPU, the reader gives up
			sampleCommitted = dmc->reading;
			sample = sampleCommitted ? UNIT_HALTING : UNIT_OFF;
		} else {
			sample = UNIT_READY;
		}
		if (dma->spriteAsked) {
			dma->spriteAsked = false;
			sprite = UNIT_HALTING;
		} else if (sprite == UNIT_HALTING) {
			sprite = UNIT_READY;
		}
		if (sample == UNIT_OFF && sprite == UNIT_OFF) {
			break;
		}
		startCycle(nes);
		bool const get = getCycle(nes);
		if (get && sample == UNIT_READY) {
			dmc->buffer = busRead(nes, dmc->address);
			dmc->full = dmc->fetched = true;
			nes->apuQuiet = 0;
			sample = UNIT_OFF;
		} else if (get && sprite == UNIT_READY && !spriteHolds) {
			spriteByte = busRead(nes, dma->spritePage << 8 | spriteCount);
			spriteHolds = true;
		} else if (!get && spriteHolds) {
			busWrite(nes, 0x2004, spriteByte);
			spriteHolds = false;
			if (++spriteCount == 256) {
				sprite = UNIT_OFF;
			}
		} else {
			// The CPU goes on with its read, over and over
			busRead(nes, held);
		}
		endCycle(nes);
	}
	// The read itself comes in the next cycle
	dma->heldCycle = nes->cpu.cycles + 1;
}

// The DMA due before the CPU's read of addressBus gets its cycle
static inline void dmaRun(struct NES* nes) {
	if (__builtin_expect(nes->dma.spriteAsked || sampleWanted(nes), 0)) {
		dmaTransfer(nes);
	}
}

// Whether a DMA halted the CPU at the last read it made
static inline bool dmaHeldRead(struct NES* nes) {
	return nes->dma.heldCycle == nes->cpu.cycles && nes->quietBudget == nes->quietGranted;
}

// The DMA units at a reset, with no DMA left, and the NMI input as if it had been off
static void dmaReset(struct NES* nes) {
	nes->dma.heldCycle = 0;
	nes->dma.spriteAsked = false;
	nes->dma.spritePage = 0;
	nes->cpu.nmiSampled = false;
}

static __attribute__((noinline)) uint8_t readFull(struct NES* nes, uint16_t address) {
	struct Cpu* cpu = &nes->cpu;
	quietEnd(nes);
	cpu->addressBus = address;
	dmaRun(nes);
	startCycle(nes);
	uint8_t value;
	uint8_t* page = nes->prgPages[address >> 12];
	if (address >= 0x6000 && page && !((nes->readHooks | nes->cheatPages) & (1 << (address >> 12)))) {
		// Program ROM, the common case
		value = page[address & 0xFFF];
		cpu->openBus = cpu->internalBus = value;
	} else if (address < 0x0800) {
		value = nes->ram[address];
		cpu->openBus = cpu->internalBus = value;
	} else {
		value = busRead(nes, address);
	}
	endCycle(nes);
	quietAhead(nes);
	return value;
}

static inline __attribute__((always_inline)) uint8_t readCycle(struct NES* nes, uint16_t address) {
	struct Cpu* cpu = &nes->cpu;
	if (__builtin_expect(nes->quietBudget > 0, 1)) {
		uint8_t* page = nes->prgPages[address >> 12];
		uint8_t value;
		// RAM's mirrors, and a VT09's second 2 KB, go through the bus
		if (address < 0x0800) {
			value = nes->ram[address];
		} else if (address >= 0x6000 && page && !((nes->readHooks | nes->cheatPages) & (1 << (address >> 12)))) {
			value = page[address & 0xFFF];
		} else {
			return readFull(nes, address);
		}
		cpu->addressBus = address;
		nes->quietBudget--;
		cpu->openBus = cpu->internalBus = value;
		return value;
	}
	return readFull(nes, address);
}

static __attribute__((noinline)) void writeFull(struct NES* nes, uint16_t address, uint8_t value) {
	quietEnd(nes);
	nes->cpu.addressBus = address;
	startCycle(nes);
	busWrite(nes, address, value);
	endCycle(nes);
	quietAhead(nes);
}

static inline __attribute__((always_inline)) void writeCycle(struct NES* nes, uint16_t address, uint8_t value) {
	if (__builtin_expect(nes->quietBudget > 0, 1) && address < 0x0800) {
		nes->cpu.addressBus = address;
		nes->quietBudget--;
		nes->cpu.openBus = nes->cpu.internalBus = value;
		nes->ram[address] = value;
		return;
	}
	writeFull(nes, address, value);
}

static inline __attribute__((always_inline)) uint8_t fetch(struct NES* nes) {
	return readCycle(nes, nes->cpu.pc++);
}

static inline __attribute__((always_inline)) uint16_t fetch16(struct NES* nes) {
	uint8_t lo = fetch(nes);
	return lo | (fetch(nes) << 8);
}

static inline void dummyFetch(struct NES* nes) {
	readCycle(nes, nes->cpu.pc);
}

static inline void push(struct NES* nes, uint8_t value) {
	writeCycle(nes, 0x100 | nes->cpu.s--, value);
}

static inline uint8_t pop(struct NES* nes) {
	return readCycle(nes, 0x100 | ++nes->cpu.s);
}

static inline __attribute__((always_inline)) void setZN(struct Cpu* cpu, uint8_t value) {
	cpu->p = (cpu->p & ~(FLAG_Z | FLAG_N)) | (value ? 0 : FLAG_Z) | (value & FLAG_N);
}

static inline __attribute__((always_inline)) void setFlag(struct Cpu* cpu, uint8_t flag, bool on) {
	cpu->p = on ? cpu->p | flag : cpu->p & ~flag;
}

// Addressing: each returns the effective address after the cycles the hardware spends on it.
// forWrite: stores and read-modify-writes always take the indexed dummy read.
static inline uint16_t addrZp(struct NES* nes) {
	return fetch(nes);
}

static inline uint16_t addrZpIndexed(struct NES* nes, uint8_t index) {
	uint8_t base = fetch(nes);
	readCycle(nes, base);
	return (uint8_t) (base + index);
}

static inline uint16_t addrAbs(struct NES* nes) {
	return fetch16(nes);
}

static inline uint16_t addrAbsIndexed(struct NES* nes, uint8_t index, bool forWrite) {
	uint16_t base = fetch16(nes);
	uint16_t address = base + index;
	if (forWrite || (address & 0xFF00) != (base & 0xFF00)) {
		readCycle(nes, (base & 0xFF00) | (address & 0xFF));
	}
	return address;
}

static inline uint16_t addrIndirectX(struct NES* nes) {
	uint8_t pointer = fetch(nes);
	readCycle(nes, pointer);
	pointer += nes->cpu.x;
	uint8_t lo = readCycle(nes, pointer);
	uint8_t hi = readCycle(nes, (uint8_t) (pointer + 1));
	return lo | (hi << 8);
}

static inline uint16_t addrIndirectY(struct NES* nes, bool forWrite) {
	uint8_t pointer = fetch(nes);
	uint8_t lo = readCycle(nes, pointer);
	uint8_t hi = readCycle(nes, (uint8_t) (pointer + 1));
	uint16_t base = lo | (hi << 8);
	uint16_t address = base + nes->cpu.y;
	if (forWrite || (address & 0xFF00) != (base & 0xFF00)) {
		readCycle(nes, (base & 0xFF00) | (address & 0xFF));
	}
	return address;
}

// Operations
static inline __attribute__((always_inline)) void adc(struct Cpu* cpu, uint8_t value) {
	unsigned sum = cpu->a + value + (cpu->p & FLAG_C);
	setFlag(cpu, FLAG_C, sum > 0xFF);
	setFlag(cpu, FLAG_V, ~(cpu->a ^ value) & (cpu->a ^ sum) & 0x80);
	cpu->a = sum;
	setZN(cpu, cpu->a);
}

static inline __attribute__((always_inline)) void sbc(struct Cpu* cpu, uint8_t value) {
	adc(cpu, value ^ 0xFF);
}

static inline __attribute__((always_inline)) void cmp(struct Cpu* cpu, uint8_t reg, uint8_t value) {
	setFlag(cpu, FLAG_C, reg >= value);
	setZN(cpu, reg - value);
}

static inline __attribute__((always_inline)) uint8_t asl(struct Cpu* cpu, uint8_t value) {
	setFlag(cpu, FLAG_C, value & 0x80);
	value <<= 1;
	setZN(cpu, value);
	return value;
}

static inline __attribute__((always_inline)) uint8_t lsr(struct Cpu* cpu, uint8_t value) {
	setFlag(cpu, FLAG_C, value & 1);
	value >>= 1;
	setZN(cpu, value);
	return value;
}

static inline __attribute__((always_inline)) uint8_t rol(struct Cpu* cpu, uint8_t value) {
	uint8_t carry = cpu->p & FLAG_C;
	setFlag(cpu, FLAG_C, value & 0x80);
	value = (value << 1) | carry;
	setZN(cpu, value);
	return value;
}

static inline __attribute__((always_inline)) uint8_t ror(struct Cpu* cpu, uint8_t value) {
	uint8_t carry = (cpu->p & FLAG_C) << 7;
	setFlag(cpu, FLAG_C, value & 1);
	value = (value >> 1) | carry;
	setZN(cpu, value);
	return value;
}

static inline __attribute__((always_inline)) void bit(struct Cpu* cpu, uint8_t value) {
	setFlag(cpu, FLAG_Z, !(cpu->a & value));
	cpu->p = (cpu->p & ~(FLAG_N | FLAG_V)) | (value & (FLAG_N | FLAG_V));
}

enum Op {
	OP_ORA, OP_AND, OP_EOR, OP_ADC, OP_SBC, OP_CMP, OP_CPX, OP_CPY, OP_LDA, OP_LDX, OP_LDY, OP_LAX, OP_BIT, OP_NOP,
	OP_ANC, OP_ALR, OP_ARR, OP_ANE, OP_AXS, OP_LXA, OP_LAS,
	OP_ASL, OP_LSR, OP_ROL, OP_ROR, OP_INC, OP_DEC, OP_SLO, OP_RLA, OP_SRE, OP_RRA, OP_DCP, OP_ISC,
	OP_STA, OP_STX, OP_STY, OP_SAX,
};

static inline __attribute__((always_inline)) void readOp(struct NES* nes, enum Op op, uint8_t value) {
	struct Cpu* cpu = &nes->cpu;
	switch (op) {
	case OP_ORA:
		cpu->a |= value;
		setZN(cpu, cpu->a);
		break;
	case OP_AND:
		cpu->a &= value;
		setZN(cpu, cpu->a);
		break;
	case OP_EOR:
		cpu->a ^= value;
		setZN(cpu, cpu->a);
		break;
	case OP_ADC:
		adc(cpu, value);
		break;
	case OP_SBC:
		sbc(cpu, value);
		break;
	case OP_CMP:
		cmp(cpu, cpu->a, value);
		break;
	case OP_CPX:
		cmp(cpu, cpu->x, value);
		break;
	case OP_CPY:
		cmp(cpu, cpu->y, value);
		break;
	case OP_LDA:
		cpu->a = value;
		setZN(cpu, value);
		break;
	case OP_LDX:
		cpu->x = value;
		setZN(cpu, value);
		break;
	case OP_LDY:
		cpu->y = value;
		setZN(cpu, value);
		break;
	case OP_LAX:
		cpu->a = cpu->x = value;
		setZN(cpu, value);
		break;
	case OP_BIT:
		bit(cpu, value);
		break;
	case OP_ANC:
		cpu->a &= value;
		setZN(cpu, cpu->a);
		setFlag(cpu, FLAG_C, cpu->a & 0x80);
		break;
	case OP_ALR:
		cpu->a = lsr(cpu, cpu->a & value);
		break;
	case OP_ARR:
		cpu->a = ((cpu->a & value) >> 1) | ((cpu->p & FLAG_C) << 7);
		setZN(cpu, cpu->a);
		setFlag(cpu, FLAG_C, cpu->a & 0x40);
		setFlag(cpu, FLAG_V, ((cpu->a >> 6) ^ (cpu->a >> 5)) & 1);
		break;
	case OP_ANE:
		cpu->a = (cpu->a | 0xEE) & cpu->x & value;
		setZN(cpu, cpu->a);
		break;
	case OP_LXA:
		cpu->a = cpu->x = (cpu->a | 0xFF) & value;
		setZN(cpu, cpu->a);
		break;
	case OP_AXS: {
		uint8_t ax = cpu->a & cpu->x;
		setFlag(cpu, FLAG_C, ax >= value);
		cpu->x = ax - value;
		setZN(cpu, cpu->x);
		break;
	}
	case OP_LAS:
		cpu->a = cpu->x = cpu->s = cpu->s & value;
		setZN(cpu, cpu->a);
		break;
	default:
		break;
	}
}

static inline __attribute__((always_inline)) uint8_t modifyOp(struct NES* nes, enum Op op, uint8_t value) {
	struct Cpu* cpu = &nes->cpu;
	switch (op) {
	case OP_ASL:
		return asl(cpu, value);
	case OP_LSR:
		return lsr(cpu, value);
	case OP_ROL:
		return rol(cpu, value);
	case OP_ROR:
		return ror(cpu, value);
	case OP_INC:
		value++;
		setZN(cpu, value);
		return value;
	case OP_DEC:
		value--;
		setZN(cpu, value);
		return value;
	case OP_SLO:
		value = asl(cpu, value);
		cpu->a |= value;
		setZN(cpu, cpu->a);
		return value;
	case OP_RLA:
		value = rol(cpu, value);
		cpu->a &= value;
		setZN(cpu, cpu->a);
		return value;
	case OP_SRE:
		value = lsr(cpu, value);
		cpu->a ^= value;
		setZN(cpu, cpu->a);
		return value;
	case OP_RRA:
		value = ror(cpu, value);
		adc(cpu, value);
		return value;
	case OP_DCP:
		value--;
		cmp(cpu, cpu->a, value);
		return value;
	case OP_ISC:
		value++;
		sbc(cpu, value);
		return value;
	default:
		return value;
	}
}

static inline __attribute__((always_inline)) uint8_t storeValue(struct Cpu* cpu, enum Op op) {
	switch (op) {
	case OP_STA:
		return cpu->a;
	case OP_STX:
		return cpu->x;
	case OP_STY:
		return cpu->y;
	default:
		return cpu->a & cpu->x;
	}
}

static inline __attribute__((always_inline)) void doRead(struct NES* nes, enum Op op, uint16_t address) {
	readOp(nes, op, readCycle(nes, address));
}

static inline __attribute__((always_inline)) void doModify(struct NES* nes, enum Op op, uint16_t address) {
	uint8_t value = readCycle(nes, address);
	writeCycle(nes, address, value);
	writeCycle(nes, address, modifyOp(nes, op, value));
}

static inline __attribute__((always_inline)) void doStore(struct NES* nes, enum Op op, uint16_t address) {
	writeCycle(nes, address, storeValue(&nes->cpu, op));
}

// SHA, SHX, SHY and TAS from the indexing on. The value goes over the bus lines the address' high byte plus one
// is on at the same time, so it's ANDed with that, and after a page crossing it's the address' high byte too.
// A DMA that halts the CPU at the read before gives that high byte time to leave (AccuracyCoin shows it of
// the value; that the address follows is inferred).
static void storeHigh(struct NES* nes, uint16_t base, uint8_t index, uint8_t value) {
	uint16_t address = base + index;
	readCycle(nes, (base & 0xFF00) | (address & 0xFF));
	if (!dmaHeldRead(nes)) {
		value &= (base >> 8) + 1;
	}
	if ((address ^ base) & 0xFF00) {
		address = value << 8 | (address & 0xFF);
	}
	writeCycle(nes, address, value);
}

// A branch from its operand on. It looks for interrupts before its second cycle, and before its fourth if
// it has one, but not before its third (NESdev Wiki, CPU interrupts).
static inline __attribute__((always_inline)) void branch(struct NES* nes, bool taken) {
	struct Cpu* cpu = &nes->cpu;
	int8_t const offset = (int8_t) fetch(nes);
	if (!taken) {
		return;
	}
	bool const nmi = cpu->prevNeedNmi, irq = cpu->prevRunIrq;
	uint16_t const target = cpu->pc + offset;
	dummyFetch(nes);
	if ((target ^ cpu->pc) & 0xFF00) {
		readCycle(nes, (cpu->pc & 0xFF00) | (target & 0xFF));
		cpu->prevNeedNmi |= nmi;
		cpu->prevRunIrq |= irq;
	} else {
		cpu->prevNeedNmi = nmi;
		cpu->prevRunIrq = irq;
	}
	cpu->pc = target;
}

static void interrupt(struct NES* nes, bool brk) {
	struct Cpu* cpu = &nes->cpu;
	push(nes, cpu->pc >> 8);
	push(nes, cpu->pc);
	uint16_t vector;
	// An NMI that arrives by now takes the vector over
	if (cpu->needNmi) {
		cpu->needNmi = false;
		vector = 0xFFFA;
	} else {
		vector = 0xFFFE;
	}
	push(nes, cpu->p | FLAG_U | (brk ? FLAG_B : 0));
	cpu->p |= FLAG_I;
	uint8_t lo = readCycle(nes, vector);
	cpu->pc = lo | (readCycle(nes, vector + 1) << 8);
	// A Pro Action Replay answers the NMI vector fetch with its handler while the game runs
	if (__builtin_expect(parHooksNmi, 0) && vector == 0xFFFA) {
		cpu->pc = parNmiVector();
	}
	// The vector fetch hides an interrupt that comes in the meantime for one instruction
	cpu->prevNeedNmi = false;
}

void cpuReset(struct NES* nes, bool hard) {
	struct Cpu* cpu = &nes->cpu;
	if (hard) {
		cpu->a = cpu->x = cpu->y = 0;
		cpu->s = 0;
		cpu->p = FLAG_I | FLAG_U;
	} else {
		cpu->p |= FLAG_I;
	}
	cpu->needNmi = cpu->prevNeedNmi = false;
	cpu->runIrq = cpu->prevRunIrq = false;
	cpu->irqLine = 0;
	cpu->jammed = false;
	dmaReset(nes);
	// The reset sequence: three reads that would be pushes, then the vector
	for (int i = 0; i < 5; i++) {
		readCycle(nes, i < 2 ? cpu->pc : 0x100 | cpu->s);
		if (i >= 2) {
			cpu->s--;
		}
	}
	uint8_t lo = readCycle(nes, 0xFFFC);
	cpu->pc = lo | (readCycle(nes, 0xFFFD) << 8);
}

uint8_t cpuPeek(struct NES* nes, uint16_t address) {
	if (address < 0x2000) {
		return *nesRam(nes, address);
	}
	if (address >= 0x4020) {
		uint8_t* page = nes->prgPages[address >> 12];
		return page ? page[address & 0xFFF] : 0;
	}
	return 0;
}

// A JMP to itself, waiting for an interrupt: whole passes (3 cycles each) are skipped while nothing can
// interrupt, as statusPoll() does, when the jump's bytes read alike on every pass (RAM, a ROM page no
// board or cheat watches, or the NSF player's own code)
static void idleJump(struct NES* nes, uint16_t at, uint64_t startClock, int startBudget) {
	// Not once the frame is over (the PPU has caught up past VBL in this jump), nor for a DualSystem's
	// two consoles, which run a few cycles apart
	if (nes->frameDone || nes->dual || nes->vsSub || nes->exactPpu || nes->slowCycles || nesExtraLines(nes) ||
		(at >> 12) != ((at + 2) >> 12)) {
		return;
	}
	int const page = at >> 12;
	bool const ram = at + 2 < 0x2000 && !(nes->cheatPages & 1);
	bool const rom = at >= 0x6000 && nes->prgPages[page] && !((nes->readHooks | nes->cheatPages) & (1 << page));
	bool const driver = nes->board == &boardNsf && nsfDriverCode(at) && nsfDriverCode(at + 2) && !(nes->cheatPages & (1 << page));
	if (!ram && !rom && !driver) {
		return;
	}
	// The clocks count the instructions before this one (unless this one has already settled them)
	if (nes->masterClock == startClock) {
		quietSettleTo(nes, startBudget);
	}
	quietEnd(nes);
	quietAhead(nes);
	int const passes = (nes->quietBudget - 16) / 3;
	if (passes > 0) {
		int skipped = passes * 3, period = nes->cpuPeriod;
		nes->slotTick = nes->masterClock + (uint64_t) (skipped - 1) * period;
		nes->masterClock += (uint64_t) skipped * period;
		nes->ppuLag += skipped * period;
		nes->apuPending += skipped;
		if (nes->board->cpuCycles) {
			nes->boardPending += skipped;
		}
		nes->cpu.cycles += skipped;
	}
	nes->quietBudget = nes->quietGranted = 0;
}

// A loop waiting on $2002 (BIT or LDA, then a branch on bit 7 or 6 back to it, 7 cycles a pass; or LDA,
// AND and BEQ or BNE, 9):
// while the flags it reads can't change and nothing else can happen, the passes it would make leave
// nothing behind but time, as the next read rewrites A, the flags and the PPU's open bus. Called at
// the read, three cycles into a pass.
static uint16_t statusPoll(struct NES* nes, uint16_t address, uint64_t startClock, int startBudget) {
	struct Cpu* cpu = &nes->cpu;
	struct Ppu* ppu = &nes->ppu;
	if ((address & 0xE007) != 0x2002 || address >= 0x4000 || nes->exactPpu || nes->slowCycles ||
		nesExtraLines(nes) || (nes->cheatPages & 4)) {
		return address;
	}
	// The clocks count the instructions before this one (unless this one has already settled them)
	if (nes->masterClock == startClock) {
		quietSettleTo(nes, startBudget);
	}
	uint8_t branch = cpuPeek(nes, cpu->pc);
	uint16_t start = cpu->pc - 3;
	// Or LDA, AND #$40 or #$80, then BEQ or BNE back: 9 cycles a pass
	uint8_t mask = 0;
	int pass = 7;
	if (branch == 0x29 && cpuPeek(nes, start) == 0xAD) {
		mask = cpuPeek(nes, cpu->pc + 1);
		branch = cpuPeek(nes, cpu->pc + 2);
		if ((mask != 0x40 && mask != 0x80) || cpuPeek(nes, cpu->pc + 3) != 0xF9 ||
			((start + 7) & 0xFF00) != (start & 0xFF00)) {
			return address;
		}
		pass = 9;
	} else if (cpuPeek(nes, cpu->pc + 1) != 0xFB || ((start + 5) & 0xFF00) != (start & 0xFF00)) {
		return address;
	}
	nesPpuSync(nes);
	bool bit7 = ppu->vblank, bit6 = ppu->hit;
	bool const masked = mask == 0x80 ? bit7 : bit6;
	bool again = mask ? (branch == 0xF0 ? !masked : branch == 0xD0 && masked) :
		branch == 0x10 ? !bit7 : branch == 0x50 && cpuPeek(nes, start) == 0x2C ? !bit6 :
		branch == 0x70 && cpuPeek(nes, start) == 0x2C ? bit6 : false;
	// With OAMADDR off 0 another sprite takes sprite 0's place (Balanced follows its evaluation)
	if (!again || bit7 || ppu->resetting || (ppu->oamAddr && !nes->dotPpu)) {
		return address;
	}
	quietEnd(nes);
	quietAhead(nes);
	int cycles = nes->quietBudget;
	int dots = ppuHitHorizon(nes);
	if (dots >= 0) {
		int byHit = dots * nes->ppuPeriod / nes->cpuPeriod;
		cycles = cycles < byHit ? cycles : byHit;
	}
	int passes = (cycles - 16) / pass;
	if (passes > 0) {
		int skipped = passes * pass, period = nes->cpuPeriod;
		nes->slotTick = nes->masterClock + (uint64_t) (skipped - 1) * period;
		nes->masterClock += (uint64_t) skipped * period;
		nes->ppuLag += skipped * period;
		nes->apuPending += skipped;
		if (nes->board->cpuCycles) {
			nes->boardPending += skipped;
		}
		cpu->cycles += skipped;
	}
	nes->quietBudget = nes->quietGranted = 0;
	return address;
}

#define READ(op, mode) doRead(nes, op, mode); break
#define MODIFY(op, mode) doModify(nes, op, mode); break
#define STORE(op, mode) doStore(nes, op, mode); break

// The bit pairs each scrambled one-chip NES swaps in its opcodes
static const uint8_t swapPairs[][2][2] = {
	[OPCODE_SWAP_5_6] = { { 5, 6 } },
	[OPCODE_SWAP_1_4] = { { 1, 4 } },
	[OPCODE_SWAP_4_5] = { { 4, 5 } },
	[OPCODE_SWAP_6_7_1_2] = { { 6, 7 }, { 1, 2 } },
	[OPCODE_SWAP_4_5_1_2] = { { 4, 5 }, { 1, 2 } },
	[OPCODE_SWAP_6_7] = { { 6, 7 } },
};

static uint8_t swapped(int kind, uint8_t opcode) {
	if (kind & OPCODE_SWAP_OTHER) {
		kind = OPCODE_SWAP_6_7_1_2;
	}
	for (int i = 0; i < 2; i++) {
		int a = swapPairs[kind][i][0], b = swapPairs[kind][i][1];
		opcode ^= (uint8_t) (((opcode >> a ^ opcode >> b) & 1) * (1 << a | 1 << b));
	}
	return opcode;
}

// A VT32 takes on its next key as it fetches a JMP or BRK (the opcode once unscrambled)
static inline void takeKey(struct NES* nes, uint8_t opcode) {
	if (opcode == 0x4C || opcode == 0x00 || opcode == 0x6C) {
		nes->opcodeKey = nes->nextKey;
	}
}

void cpuStep(struct NES* nes) {
	struct Cpu* cpu = &nes->cpu;
	if (cpu->jammed) {
		readCycle(nes, 0xFFFF);
		quietSettle(nes);
		return;
	}
	// Quiet cycles go uncounted until the budget runs out (cpuSettle())
	uint64_t const startClock = nes->masterClock;
	int const startBudget = nes->quietBudget;
	uint8_t opcode = fetch(nes);
	if (__builtin_expect(cpu->opcodeSwap, 0)) {
		if (cpu->opcodeSwap == OPCODE_SWAP_XOR) {
			opcode ^= nes->opcodeKey;
			takeKey(nes, opcode);
		} else if (cpu->opcodeSwap < OPCODE_SWAP_OFF) {
			opcode = swapped(cpu->opcodeSwap, opcode);
		}
	}
	switch (opcode) {
	// Loads, arithmetic and compares
	case 0x09: READ(OP_ORA, cpu->pc++);
	case 0x05: READ(OP_ORA, addrZp(nes));
	case 0x15: READ(OP_ORA, addrZpIndexed(nes, cpu->x));
	case 0x0D: READ(OP_ORA, addrAbs(nes));
	case 0x1D: READ(OP_ORA, addrAbsIndexed(nes, cpu->x, false));
	case 0x19: READ(OP_ORA, addrAbsIndexed(nes, cpu->y, false));
	case 0x01: READ(OP_ORA, addrIndirectX(nes));
	case 0x11: READ(OP_ORA, addrIndirectY(nes, false));
	case 0x29: READ(OP_AND, cpu->pc++);
	case 0x25: READ(OP_AND, addrZp(nes));
	case 0x35: READ(OP_AND, addrZpIndexed(nes, cpu->x));
	case 0x2D: READ(OP_AND, addrAbs(nes));
	case 0x3D: READ(OP_AND, addrAbsIndexed(nes, cpu->x, false));
	case 0x39: READ(OP_AND, addrAbsIndexed(nes, cpu->y, false));
	case 0x21: READ(OP_AND, addrIndirectX(nes));
	case 0x31: READ(OP_AND, addrIndirectY(nes, false));
	case 0x49: READ(OP_EOR, cpu->pc++);
	case 0x45: READ(OP_EOR, addrZp(nes));
	case 0x55: READ(OP_EOR, addrZpIndexed(nes, cpu->x));
	case 0x4D: READ(OP_EOR, addrAbs(nes));
	case 0x5D: READ(OP_EOR, addrAbsIndexed(nes, cpu->x, false));
	case 0x59: READ(OP_EOR, addrAbsIndexed(nes, cpu->y, false));
	case 0x41: READ(OP_EOR, addrIndirectX(nes));
	case 0x51: READ(OP_EOR, addrIndirectY(nes, false));
	case 0x69: READ(OP_ADC, cpu->pc++);
	case 0x65: READ(OP_ADC, addrZp(nes));
	case 0x75: READ(OP_ADC, addrZpIndexed(nes, cpu->x));
	case 0x6D: READ(OP_ADC, addrAbs(nes));
	case 0x7D: READ(OP_ADC, addrAbsIndexed(nes, cpu->x, false));
	case 0x79: READ(OP_ADC, addrAbsIndexed(nes, cpu->y, false));
	case 0x61: READ(OP_ADC, addrIndirectX(nes));
	case 0x71: READ(OP_ADC, addrIndirectY(nes, false));
	case 0xE9: case 0xEB: READ(OP_SBC, cpu->pc++);
	case 0xE5: READ(OP_SBC, addrZp(nes));
	case 0xF5: READ(OP_SBC, addrZpIndexed(nes, cpu->x));
	case 0xED: READ(OP_SBC, addrAbs(nes));
	case 0xFD: READ(OP_SBC, addrAbsIndexed(nes, cpu->x, false));
	case 0xF9: READ(OP_SBC, addrAbsIndexed(nes, cpu->y, false));
	case 0xE1: READ(OP_SBC, addrIndirectX(nes));
	case 0xF1: READ(OP_SBC, addrIndirectY(nes, false));
	case 0xC9: READ(OP_CMP, cpu->pc++);
	case 0xC5: READ(OP_CMP, addrZp(nes));
	case 0xD5: READ(OP_CMP, addrZpIndexed(nes, cpu->x));
	case 0xCD: READ(OP_CMP, addrAbs(nes));
	case 0xDD: READ(OP_CMP, addrAbsIndexed(nes, cpu->x, false));
	case 0xD9: READ(OP_CMP, addrAbsIndexed(nes, cpu->y, false));
	case 0xC1: READ(OP_CMP, addrIndirectX(nes));
	case 0xD1: READ(OP_CMP, addrIndirectY(nes, false));
	case 0xE0: READ(OP_CPX, cpu->pc++);
	case 0xE4: READ(OP_CPX, addrZp(nes));
	case 0xEC: READ(OP_CPX, addrAbs(nes));
	case 0xC0: READ(OP_CPY, cpu->pc++);
	case 0xC4: READ(OP_CPY, addrZp(nes));
	case 0xCC: READ(OP_CPY, addrAbs(nes));
	case 0x24: READ(OP_BIT, addrZp(nes));
	case 0x2C: READ(OP_BIT, statusPoll(nes, addrAbs(nes), startClock, startBudget));
	case 0xA9: READ(OP_LDA, cpu->pc++);
	case 0xA5: READ(OP_LDA, addrZp(nes));
	case 0xB5: READ(OP_LDA, addrZpIndexed(nes, cpu->x));
	case 0xAD: READ(OP_LDA, statusPoll(nes, addrAbs(nes), startClock, startBudget));
	case 0xBD: READ(OP_LDA, addrAbsIndexed(nes, cpu->x, false));
	case 0xB9: READ(OP_LDA, addrAbsIndexed(nes, cpu->y, false));
	case 0xA1: READ(OP_LDA, addrIndirectX(nes));
	case 0xB1: READ(OP_LDA, addrIndirectY(nes, false));
	case 0xA2: READ(OP_LDX, cpu->pc++);
	case 0xA6: READ(OP_LDX, addrZp(nes));
	case 0xB6: READ(OP_LDX, addrZpIndexed(nes, cpu->y));
	case 0xAE: READ(OP_LDX, addrAbs(nes));
	case 0xBE: READ(OP_LDX, addrAbsIndexed(nes, cpu->y, false));
	case 0xA0: READ(OP_LDY, cpu->pc++);
	case 0xA4: READ(OP_LDY, addrZp(nes));
	case 0xB4: READ(OP_LDY, addrZpIndexed(nes, cpu->x));
	case 0xAC: READ(OP_LDY, addrAbs(nes));
	case 0xBC: READ(OP_LDY, addrAbsIndexed(nes, cpu->x, false));
	// Unofficial loads and immediates
	case 0xA7: READ(OP_LAX, addrZp(nes));
	case 0xB7: READ(OP_LAX, addrZpIndexed(nes, cpu->y));
	case 0xAF: READ(OP_LAX, addrAbs(nes));
	case 0xBF: READ(OP_LAX, addrAbsIndexed(nes, cpu->y, false));
	case 0xA3: READ(OP_LAX, addrIndirectX(nes));
	case 0xB3: READ(OP_LAX, addrIndirectY(nes, false));
	case 0xAB: READ(OP_LXA, cpu->pc++);
	case 0x0B: case 0x2B: READ(OP_ANC, cpu->pc++);
	case 0x4B: READ(OP_ALR, cpu->pc++);
	case 0x6B: READ(OP_ARR, cpu->pc++);
	case 0x8B: READ(OP_ANE, cpu->pc++);
	case 0xCB: READ(OP_AXS, cpu->pc++);
	case 0xBB: READ(OP_LAS, addrAbsIndexed(nes, cpu->y, false));
	// NOPs that read
	case 0x80: case 0x82: case 0x89: case 0xC2: case 0xE2: READ(OP_NOP, cpu->pc++);
	case 0x04: case 0x44: case 0x64: READ(OP_NOP, addrZp(nes));
	case 0x14: case 0x34: case 0x54: case 0x74: case 0xD4: case 0xF4: READ(OP_NOP, addrZpIndexed(nes, cpu->x));
	case 0x0C: READ(OP_NOP, addrAbs(nes));
	case 0x1C: case 0x3C: case 0x5C: case 0x7C: case 0xDC: case 0xFC:
		READ(OP_NOP, addrAbsIndexed(nes, cpu->x, false));
	case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xEA: case 0xFA:
		dummyFetch(nes);
		break;

	// Read-modify-writes
	case 0x0A: dummyFetch(nes); cpu->a = asl(cpu, cpu->a); break;
	case 0x4A: dummyFetch(nes); cpu->a = lsr(cpu, cpu->a); break;
	case 0x2A: dummyFetch(nes); cpu->a = rol(cpu, cpu->a); break;
	case 0x6A: dummyFetch(nes); cpu->a = ror(cpu, cpu->a); break;
	case 0x06: MODIFY(OP_ASL, addrZp(nes));
	case 0x16: MODIFY(OP_ASL, addrZpIndexed(nes, cpu->x));
	case 0x0E: MODIFY(OP_ASL, addrAbs(nes));
	case 0x1E: MODIFY(OP_ASL, addrAbsIndexed(nes, cpu->x, true));
	case 0x46: MODIFY(OP_LSR, addrZp(nes));
	case 0x56: MODIFY(OP_LSR, addrZpIndexed(nes, cpu->x));
	case 0x4E: MODIFY(OP_LSR, addrAbs(nes));
	case 0x5E: MODIFY(OP_LSR, addrAbsIndexed(nes, cpu->x, true));
	case 0x26: MODIFY(OP_ROL, addrZp(nes));
	case 0x36: MODIFY(OP_ROL, addrZpIndexed(nes, cpu->x));
	case 0x2E: MODIFY(OP_ROL, addrAbs(nes));
	case 0x3E: MODIFY(OP_ROL, addrAbsIndexed(nes, cpu->x, true));
	case 0x66: MODIFY(OP_ROR, addrZp(nes));
	case 0x76: MODIFY(OP_ROR, addrZpIndexed(nes, cpu->x));
	case 0x6E: MODIFY(OP_ROR, addrAbs(nes));
	case 0x7E: MODIFY(OP_ROR, addrAbsIndexed(nes, cpu->x, true));
	case 0xE6: MODIFY(OP_INC, addrZp(nes));
	case 0xF6: MODIFY(OP_INC, addrZpIndexed(nes, cpu->x));
	case 0xEE: MODIFY(OP_INC, addrAbs(nes));
	case 0xFE: MODIFY(OP_INC, addrAbsIndexed(nes, cpu->x, true));
	case 0xC6: MODIFY(OP_DEC, addrZp(nes));
	case 0xD6: MODIFY(OP_DEC, addrZpIndexed(nes, cpu->x));
	case 0xCE: MODIFY(OP_DEC, addrAbs(nes));
	case 0xDE: MODIFY(OP_DEC, addrAbsIndexed(nes, cpu->x, true));
	case 0x07: MODIFY(OP_SLO, addrZp(nes));
	case 0x17: MODIFY(OP_SLO, addrZpIndexed(nes, cpu->x));
	case 0x0F: MODIFY(OP_SLO, addrAbs(nes));
	case 0x1F: MODIFY(OP_SLO, addrAbsIndexed(nes, cpu->x, true));
	case 0x1B: MODIFY(OP_SLO, addrAbsIndexed(nes, cpu->y, true));
	case 0x03: MODIFY(OP_SLO, addrIndirectX(nes));
	case 0x13: MODIFY(OP_SLO, addrIndirectY(nes, true));
	case 0x27: MODIFY(OP_RLA, addrZp(nes));
	case 0x37: MODIFY(OP_RLA, addrZpIndexed(nes, cpu->x));
	case 0x2F: MODIFY(OP_RLA, addrAbs(nes));
	case 0x3F: MODIFY(OP_RLA, addrAbsIndexed(nes, cpu->x, true));
	case 0x3B: MODIFY(OP_RLA, addrAbsIndexed(nes, cpu->y, true));
	case 0x23: MODIFY(OP_RLA, addrIndirectX(nes));
	case 0x33: MODIFY(OP_RLA, addrIndirectY(nes, true));
	case 0x47: MODIFY(OP_SRE, addrZp(nes));
	case 0x57: MODIFY(OP_SRE, addrZpIndexed(nes, cpu->x));
	case 0x4F: MODIFY(OP_SRE, addrAbs(nes));
	case 0x5F: MODIFY(OP_SRE, addrAbsIndexed(nes, cpu->x, true));
	case 0x5B: MODIFY(OP_SRE, addrAbsIndexed(nes, cpu->y, true));
	case 0x43: MODIFY(OP_SRE, addrIndirectX(nes));
	case 0x53: MODIFY(OP_SRE, addrIndirectY(nes, true));
	case 0x67: MODIFY(OP_RRA, addrZp(nes));
	case 0x77: MODIFY(OP_RRA, addrZpIndexed(nes, cpu->x));
	case 0x6F: MODIFY(OP_RRA, addrAbs(nes));
	case 0x7F: MODIFY(OP_RRA, addrAbsIndexed(nes, cpu->x, true));
	case 0x7B: MODIFY(OP_RRA, addrAbsIndexed(nes, cpu->y, true));
	case 0x63: MODIFY(OP_RRA, addrIndirectX(nes));
	case 0x73: MODIFY(OP_RRA, addrIndirectY(nes, true));
	case 0xC7: MODIFY(OP_DCP, addrZp(nes));
	case 0xD7: MODIFY(OP_DCP, addrZpIndexed(nes, cpu->x));
	case 0xCF: MODIFY(OP_DCP, addrAbs(nes));
	case 0xDF: MODIFY(OP_DCP, addrAbsIndexed(nes, cpu->x, true));
	case 0xDB: MODIFY(OP_DCP, addrAbsIndexed(nes, cpu->y, true));
	case 0xC3: MODIFY(OP_DCP, addrIndirectX(nes));
	case 0xD3: MODIFY(OP_DCP, addrIndirectY(nes, true));
	case 0xE7: MODIFY(OP_ISC, addrZp(nes));
	case 0xF7: MODIFY(OP_ISC, addrZpIndexed(nes, cpu->x));
	case 0xEF: MODIFY(OP_ISC, addrAbs(nes));
	case 0xFF: MODIFY(OP_ISC, addrAbsIndexed(nes, cpu->x, true));
	case 0xFB: MODIFY(OP_ISC, addrAbsIndexed(nes, cpu->y, true));
	case 0xE3: MODIFY(OP_ISC, addrIndirectX(nes));
	case 0xF3: MODIFY(OP_ISC, addrIndirectY(nes, true));

	// Stores
	case 0x85: STORE(OP_STA, addrZp(nes));
	case 0x95: STORE(OP_STA, addrZpIndexed(nes, cpu->x));
	case 0x8D: STORE(OP_STA, addrAbs(nes));
	case 0x9D: STORE(OP_STA, addrAbsIndexed(nes, cpu->x, true));
	case 0x99: STORE(OP_STA, addrAbsIndexed(nes, cpu->y, true));
	case 0x81: STORE(OP_STA, addrIndirectX(nes));
	case 0x91: STORE(OP_STA, addrIndirectY(nes, true));
	case 0x86: STORE(OP_STX, addrZp(nes));
	case 0x96: STORE(OP_STX, addrZpIndexed(nes, cpu->y));
	case 0x8E: STORE(OP_STX, addrAbs(nes));
	case 0x84: STORE(OP_STY, addrZp(nes));
	case 0x94: STORE(OP_STY, addrZpIndexed(nes, cpu->x));
	case 0x8C: STORE(OP_STY, addrAbs(nes));
	case 0x87: STORE(OP_SAX, addrZp(nes));
	case 0x97: STORE(OP_SAX, addrZpIndexed(nes, cpu->y));
	case 0x8F: STORE(OP_SAX, addrAbs(nes));
	case 0x83: STORE(OP_SAX, addrIndirectX(nes));
	case 0x9F: storeHigh(nes, fetch16(nes), cpu->y, cpu->a & cpu->x); break;
	case 0x93: {
		uint8_t pointer = fetch(nes);
		uint8_t lo = readCycle(nes, pointer);
		uint8_t hi = readCycle(nes, (uint8_t) (pointer + 1));
		storeHigh(nes, lo | (hi << 8), cpu->y, cpu->a & cpu->x);
		break;
	}
	case 0x9E: storeHigh(nes, fetch16(nes), cpu->y, cpu->x); break;
	case 0x9C: storeHigh(nes, fetch16(nes), cpu->x, cpu->y); break;
	case 0x9B:
		cpu->s = cpu->a & cpu->x;
		storeHigh(nes, fetch16(nes), cpu->y, cpu->a & cpu->x);
		break;

	// Registers and flags
	case 0xAA: dummyFetch(nes); cpu->x = cpu->a; setZN(cpu, cpu->x); break;
	case 0x8A: dummyFetch(nes); cpu->a = cpu->x; setZN(cpu, cpu->a); break;
	case 0xA8: dummyFetch(nes); cpu->y = cpu->a; setZN(cpu, cpu->y); break;
	case 0x98: dummyFetch(nes); cpu->a = cpu->y; setZN(cpu, cpu->a); break;
	case 0xBA: dummyFetch(nes); cpu->x = cpu->s; setZN(cpu, cpu->x); break;
	case 0x9A: dummyFetch(nes); cpu->s = cpu->x; break;
	case 0xE8: dummyFetch(nes); cpu->x++; setZN(cpu, cpu->x); break;
	case 0xCA: dummyFetch(nes); cpu->x--; setZN(cpu, cpu->x); break;
	case 0xC8: dummyFetch(nes); cpu->y++; setZN(cpu, cpu->y); break;
	case 0x88: dummyFetch(nes); cpu->y--; setZN(cpu, cpu->y); break;
	case 0x18: dummyFetch(nes); cpu->p &= ~FLAG_C; break;
	case 0x38: dummyFetch(nes); cpu->p |= FLAG_C; break;
	case 0x58: dummyFetch(nes); cpu->p &= ~FLAG_I; quietEnd(nes); break;
	case 0x78: dummyFetch(nes); cpu->p |= FLAG_I; break;
	case 0xB8: dummyFetch(nes); cpu->p &= ~FLAG_V; break;
	case 0xD8: dummyFetch(nes); cpu->p &= ~FLAG_D; break;
	case 0xF8: dummyFetch(nes); cpu->p |= FLAG_D; break;

	// Stack
	case 0x48: dummyFetch(nes); push(nes, cpu->a); break;
	case 0x08: dummyFetch(nes); push(nes, cpu->p | FLAG_B | FLAG_U); break;
	case 0x68:
		dummyFetch(nes);
		readCycle(nes, 0x100 | cpu->s);
		cpu->a = pop(nes);
		setZN(cpu, cpu->a);
		break;
	case 0x28:
		dummyFetch(nes);
		readCycle(nes, 0x100 | cpu->s);
		cpu->p = (pop(nes) & ~FLAG_B) | FLAG_U;
		quietEnd(nes);
		break;

	// Jumps and returns
	case 0x4C: {
		uint16_t const at = cpu->pc - 1;
		cpu->pc = fetch16(nes);
		if (cpu->pc == at) {
			idleJump(nes, at, startClock, startBudget);
		}
		break;
	}
	case 0x6C: {
		uint16_t pointer = fetch16(nes);
		uint8_t lo = readCycle(nes, pointer);
		uint8_t hi = readCycle(nes, (pointer & 0xFF00) | ((pointer + 1) & 0xFF));
		cpu->pc = lo | (hi << 8);
		break;
	}
	case 0x20: {
		uint8_t lo = fetch(nes);
		readCycle(nes, 0x100 | cpu->s);
		push(nes, cpu->pc >> 8);
		push(nes, cpu->pc);
		cpu->pc = lo | (fetch(nes) << 8);
		break;
	}
	case 0x60: {
		dummyFetch(nes);
		readCycle(nes, 0x100 | cpu->s);
		uint8_t lo = pop(nes);
		cpu->pc = lo | (pop(nes) << 8);
		fetch(nes);
		break;
	}
	case 0x40: {
		dummyFetch(nes);
		readCycle(nes, 0x100 | cpu->s);
		cpu->p = (pop(nes) & ~FLAG_B) | FLAG_U;
		quietEnd(nes);
		uint8_t lo = pop(nes);
		cpu->pc = lo | (pop(nes) << 8);
		break;
	}
	case 0x00:
		fetch(nes);
		interrupt(nes, true);
		break;

	// Branches
	case 0x10: branch(nes, !(cpu->p & FLAG_N)); break;
	case 0x30: branch(nes, cpu->p & FLAG_N); break;
	case 0x50: branch(nes, !(cpu->p & FLAG_V)); break;
	case 0x70: branch(nes, cpu->p & FLAG_V); break;
	case 0x90: branch(nes, !(cpu->p & FLAG_C)); break;
	case 0xB0: branch(nes, cpu->p & FLAG_C); break;
	case 0xD0: branch(nes, !(cpu->p & FLAG_Z)); break;
	case 0xF0: branch(nes, cpu->p & FLAG_Z); break;

	// The opcodes that lock the CPU up
	default:
		cpu->jammed = true;
		break;
	}

	if (cpu->prevNeedNmi || cpu->prevRunIrq) {
		uint8_t const next = readCycle(nes, cpu->pc);
		if (__builtin_expect(cpu->opcodeSwap == OPCODE_SWAP_XOR, 0)) {
			takeKey(nes, next ^ nes->opcodeKey);
		}
		dummyFetch(nes);
		interrupt(nes, false);
	}
}

void cpuSettle(struct NES* nes) {
	quietSettle(nes);
}

// A burst: instructions one after another while the quiet budget covers the longest, each as cpuStep() would run it: with
// nothing to look at between two cycles only the bus' last address and value are kept. One that touches
// anything but RAM below $0800 or plain PRG, that can let an interrupt in or that is rare is cpuStep()'s,
// as is one whose bytes come from the last two of a page.
enum { LONGEST_INSTRUCTION = 8 };

static __attribute__((noinline)) void cpuBurst(struct NES* nes) {
	struct Cpu* cpu = &nes->cpu;
	uint8_t* const ram = nes->ram;
	unsigned const hooks = nes->readHooks | nes->cheatPages;
	int budget = nes->quietBudget;
	unsigned pc = cpu->pc, bus = cpu->addressBus;
	uint8_t a = cpu->a, x = cpu->x, y = cpu->y, s = cpu->s, data = cpu->openBus;
	// Z is a low byte of 0, N either's bit 7 (BIT takes them from two values)
	unsigned zn = (cpu->p & FLAG_Z ? 0 : 1) | (cpu->p & FLAG_N) << 8;
	unsigned carry = cpu->p & FLAG_C, overflow = cpu->p & FLAG_V;
	uint8_t rest = cpu->p & ~(FLAG_Z | FLAG_N | FLAG_C | FLAG_V);
	const uint8_t* code = NULL;
	unsigned base = 0, span = 0;
	const uint8_t* op;
	uint8_t v;
	static const void* const handlers[256] = {
		&&leave, &&op01, &&leave, &&leave, &&leave, &&op05, &&op06, &&leave, &&leave, &&op09, &&op0A, &&leave, &&leave, &&op0D, &&op0E, &&leave,
		&&op10, &&op11, &&leave, &&leave, &&leave, &&op15, &&op16, &&leave, &&op18, &&op19, &&leave, &&leave, &&leave, &&op1D, &&op1E, &&leave,
		&&op20, &&op21, &&leave, &&leave, &&op24, &&op25, &&op26, &&leave, &&leave, &&op29, &&op2A, &&leave, &&op2C, &&op2D, &&op2E, &&leave,
		&&op30, &&op31, &&leave, &&leave, &&leave, &&op35, &&op36, &&leave, &&op38, &&op39, &&leave, &&leave, &&leave, &&op3D, &&op3E, &&leave,
		&&leave, &&op41, &&leave, &&leave, &&leave, &&op45, &&op46, &&leave, &&op48, &&op49, &&op4A, &&leave, &&op4C, &&op4D, &&op4E, &&leave,
		&&op50, &&op51, &&leave, &&leave, &&leave, &&op55, &&op56, &&leave, &&leave, &&op59, &&leave, &&leave, &&leave, &&op5D, &&op5E, &&leave,
		&&op60, &&op61, &&leave, &&leave, &&leave, &&op65, &&op66, &&leave, &&op68, &&op69, &&op6A, &&leave, &&op6C, &&op6D, &&op6E, &&leave,
		&&op70, &&op71, &&leave, &&leave, &&leave, &&op75, &&op76, &&leave, &&op78, &&op79, &&leave, &&leave, &&leave, &&op7D, &&op7E, &&leave,
		&&leave, &&op81, &&leave, &&leave, &&op84, &&op85, &&op86, &&leave, &&op88, &&leave, &&op8A, &&leave, &&op8C, &&op8D, &&op8E, &&leave,
		&&op90, &&op91, &&leave, &&leave, &&op94, &&op95, &&op96, &&leave, &&op98, &&op99, &&op9A, &&leave, &&leave, &&op9D, &&leave, &&leave,
		&&opA0, &&opA1, &&opA2, &&leave, &&opA4, &&opA5, &&opA6, &&leave, &&opA8, &&opA9, &&opAA, &&leave, &&opAC, &&opAD, &&opAE, &&leave,
		&&opB0, &&opB1, &&leave, &&leave, &&opB4, &&opB5, &&opB6, &&leave, &&opB8, &&opB9, &&opBA, &&leave, &&opBC, &&opBD, &&opBE, &&leave,
		&&opC0, &&opC1, &&leave, &&leave, &&opC4, &&opC5, &&opC6, &&leave, &&opC8, &&opC9, &&opCA, &&leave, &&opCC, &&opCD, &&opCE, &&leave,
		&&opD0, &&opD1, &&leave, &&leave, &&leave, &&opD5, &&opD6, &&leave, &&opD8, &&opD9, &&leave, &&leave, &&leave, &&opDD, &&opDE, &&leave,
		&&opE0, &&opE1, &&leave, &&leave, &&opE4, &&opE5, &&opE6, &&leave, &&opE8, &&opE9, &&opEA, &&leave, &&opEC, &&opED, &&opEE, &&leave,
		&&opF0, &&opF1, &&leave, &&leave, &&leave, &&opF5, &&opF6, &&leave, &&leave, &&opF9, &&leave, &&leave, &&leave, &&opFD, &&opFE, &&leave,
	};

// Reads of RAM and plain PRG; the instruction is left to cpuStep() before anything has changed otherwise
#define LOAD(value, address) do { \
		unsigned const from = (address); \
		if (from < 0x0800) { \
			value = ram[from]; \
		} else { \
			const uint8_t* const page = nes->prgPages[from >> 12]; \
			if (from < 0x6000 || !page || (hooks >> (from >> 12) & 1)) { \
				goto leave; \
			} \
			value = page[from & 0xFFF]; \
		} \
	} while (0)
// Each instruction goes straight on to the next one's code
#define DISPATCH() do { \
		if (budget < LONGEST_INSTRUCTION) { \
			goto leave; \
		} \
		if (__builtin_expect(pc - base >= span, 0)) { \
			goto page; \
		} \
		op = code + (pc - base); \
		goto *handlers[op[0]]; \
	} while (0)
#define OP(opcode) op##opcode:
#define NEXT(length, cycles) pc += (length); budget -= (cycles); DISPATCH()
#define SET_ZN(value) zn = (uint8_t) (value)
#define ZP op[1]
#define ZPX (uint8_t) (op[1] + x)
#define ZPY (uint8_t) (op[1] + y)
#define ABS (op[1] | (unsigned) op[2] << 8)
#define OPERATE(DO, address, length, cycles) { \
		unsigned const at = (address); \
		LOAD(v, at); \
		bus = at; \
		data = v; \
		DO; \
		NEXT(length, cycles); \
	}
#define OPERATE_IMM(DO) v = data = op[1]; bus = pc + 1; DO; NEXT(2, 2)
#define INDEXED(DO, from, index, length, cycles) { \
		unsigned const start = (from), at = (start + (index)) & 0xFFFF, crossed = (start ^ at) >> 8 & 1; \
		if (crossed) { \
			LOAD(v, (start & 0xFF00) | (at & 0xFF)); \
		} \
		LOAD(v, at); \
		bus = at; \
		data = v; \
		DO; \
		NEXT(length, (cycles) + (int) crossed); \
	}
#define POINTER(at) (ram[at] | ram[(uint8_t) ((at) + 1)] << 8)
#define ALL_MODES(h, k, DO) \
		op##h##9: OPERATE_IMM(DO); \
		op##h##5: OPERATE(DO, ZP, 2, 3) \
		op##k##5: OPERATE(DO, ZPX, 2, 4) \
		op##h##D: OPERATE(DO, ABS, 3, 4) \
		op##k##D: INDEXED(DO, ABS, x, 3, 4) \
		op##k##9: INDEXED(DO, ABS, y, 3, 4) \
		op##h##1: OPERATE(DO, POINTER(ZPX), 2, 6) \
		op##k##1: INDEXED(DO, POINTER(op[1]), y, 2, 5)
#define STORE_AT(value, address, length, cycles) { \
		unsigned const at = (address); \
		if (at >= 0x0800) { \
			goto leave; \
		} \
		bus = at; \
		ram[at] = data = (value); \
		NEXT(length, cycles); \
	}
// (The indexed dummy read is of RAM too when the address is: a base above $0800 only gets there around $FFFF)
#define STORE_INDEXED(value, from, index, length, cycles) { \
		unsigned const start = (from); \
		if (start >= 0x0800) { \
			goto leave; \
		} \
		STORE_AT(value, start + (index), length, cycles) \
	}
#define MODIFY_AT(DO, address, length, cycles) { \
		unsigned const at = (address); \
		if (at >= 0x0800) { \
			goto leave; \
		} \
		v = ram[at]; \
		DO; \
		SET_ZN(v); \
		bus = at; \
		ram[at] = data = v; \
		NEXT(length, cycles); \
	}
#define MODIFY_MODES(h, k, DO) \
		op##h##6: MODIFY_AT(DO, ZP, 2, 5) \
		op##k##6: MODIFY_AT(DO, ZPX, 2, 6) \
		op##h##E: MODIFY_AT(DO, ABS, 3, 6) \
		op##k##E: if (ABS >= 0x0800) { goto leave; } MODIFY_AT(DO, ABS + x, 3, 7)
#define IMPLIED(DO) data = op[1]; bus = pc + 1; DO; NEXT(1, 2)
#define BRANCH(condition) { \
		data = op[1]; \
		bus = pc + 1; \
		if (condition) { \
			unsigned const next = pc + 2, to = (next + (int8_t) data) & 0xFFFF; \
			bus = next; \
			budget--; \
			if ((to ^ next) & 0xFF00) { \
				bus = (next & 0xFF00) | (to & 0xFF); \
				budget--; \
			} \
			data = code[bus - base]; \
			pc = to; \
			NEXT(0, 2); \
		} \
		NEXT(2, 2); \
	}
#define ADD(value) { \
		unsigned const with = (value); \
		unsigned const sum = a + with + carry; \
		carry = sum >> 8; \
		overflow = (~(a ^ with) & (a ^ sum) & 0x80) >> 1; \
		a = (uint8_t) sum; \
		SET_ZN(a); \
	}
#define COMPARE(reg) carry = (reg) >= v; SET_ZN((reg) - v)
#define DO_ORA a |= v; SET_ZN(a)
#define DO_AND a &= v; SET_ZN(a)
#define DO_EOR a ^= v; SET_ZN(a)
#define DO_ADC ADD(v)
#define DO_SBC ADD((uint8_t) ~v)
#define DO_CMP COMPARE(a)
#define DO_LDA a = v; SET_ZN(v)
#define DO_LDX x = v; SET_ZN(v)
#define DO_LDY y = v; SET_ZN(v)
#define DO_ASL carry = v >> 7; v = (uint8_t) (v << 1)
#define DO_LSR carry = v & 1; v >>= 1
#define DO_ROL { unsigned const in = carry; carry = v >> 7; v = (uint8_t) (v << 1 | in); }
#define DO_ROR { unsigned const in = carry; carry = v & 1; v = (uint8_t) (v >> 1 | in << 7); }

	DISPATCH();
page:
	// Another page, or none this can run from
	base = pc & 0xF000;
	if (pc < 0x0800) {
		code = ram;
		span = 0x0800 - 2;
	} else {
		code = nes->prgPages[pc >> 12];
		span = pc < 0x6000 || !code || (hooks >> (pc >> 12) & 1) ? 0 : 0x1000 - 2;
	}
	if (pc - base >= span) {
		goto leave;
	}
	DISPATCH();

		ALL_MODES(0, 1, DO_ORA)
		ALL_MODES(2, 3, DO_AND)
		ALL_MODES(4, 5, DO_EOR)
		ALL_MODES(6, 7, DO_ADC)
		ALL_MODES(A, B, DO_LDA)
		ALL_MODES(C, D, DO_CMP)
		ALL_MODES(E, F, DO_SBC)
		OP(A2) OPERATE_IMM(DO_LDX);
		OP(A6) OPERATE(DO_LDX, ZP, 2, 3)
		OP(B6) OPERATE(DO_LDX, ZPY, 2, 4)
		OP(AE) OPERATE(DO_LDX, ABS, 3, 4)
		OP(BE) INDEXED(DO_LDX, ABS, y, 3, 4)
		OP(A0) OPERATE_IMM(DO_LDY);
		OP(A4) OPERATE(DO_LDY, ZP, 2, 3)
		OP(B4) OPERATE(DO_LDY, ZPX, 2, 4)
		OP(AC) OPERATE(DO_LDY, ABS, 3, 4)
		OP(BC) INDEXED(DO_LDY, ABS, x, 3, 4)
		OP(E0) OPERATE_IMM(COMPARE(x));
		OP(E4) OPERATE(COMPARE(x), ZP, 2, 3)
		OP(EC) OPERATE(COMPARE(x), ABS, 3, 4)
		OP(C0) OPERATE_IMM(COMPARE(y));
		OP(C4) OPERATE(COMPARE(y), ZP, 2, 3)
		OP(CC) OPERATE(COMPARE(y), ABS, 3, 4)
		OP(24) OPERATE(zn = (a & v) | (v & 0x80) << 8; overflow = v & FLAG_V, ZP, 2, 3)
		OP(2C) OPERATE(zn = (a & v) | (v & 0x80) << 8; overflow = v & FLAG_V, ABS, 3, 4)

		OP(85) STORE_AT(a, ZP, 2, 3)
		OP(95) STORE_AT(a, ZPX, 2, 4)
		OP(8D) STORE_AT(a, ABS, 3, 4)
		OP(9D) STORE_INDEXED(a, ABS, x, 3, 5)
		OP(99) STORE_INDEXED(a, ABS, y, 3, 5)
		OP(81) STORE_AT(a, POINTER(ZPX), 2, 6)
		OP(91) STORE_INDEXED(a, POINTER(op[1]), y, 2, 6)
		OP(86) STORE_AT(x, ZP, 2, 3)
		OP(96) STORE_AT(x, ZPY, 2, 4)
		OP(8E) STORE_AT(x, ABS, 3, 4)
		OP(84) STORE_AT(y, ZP, 2, 3)
		OP(94) STORE_AT(y, ZPX, 2, 4)
		OP(8C) STORE_AT(y, ABS, 3, 4)

		MODIFY_MODES(0, 1, DO_ASL)
		MODIFY_MODES(4, 5, DO_LSR)
		MODIFY_MODES(2, 3, DO_ROL)
		MODIFY_MODES(6, 7, DO_ROR)
		MODIFY_MODES(C, D, v--)
		MODIFY_MODES(E, F, v++)
		OP(0A) IMPLIED(v = a; DO_ASL; a = v; SET_ZN(a));
		OP(4A) IMPLIED(v = a; DO_LSR; a = v; SET_ZN(a));
		OP(2A) IMPLIED(v = a; DO_ROL; a = v; SET_ZN(a));
		OP(6A) IMPLIED(v = a; DO_ROR; a = v; SET_ZN(a));

		OP(AA) IMPLIED(x = a; SET_ZN(x));
		OP(A8) IMPLIED(y = a; SET_ZN(y));
		OP(8A) IMPLIED(a = x; SET_ZN(a));
		OP(98) IMPLIED(a = y; SET_ZN(a));
		OP(BA) IMPLIED(x = s; SET_ZN(x));
		OP(9A) IMPLIED(s = x);
		OP(E8) IMPLIED(x++; SET_ZN(x));
		OP(CA) IMPLIED(x--; SET_ZN(x));
		OP(C8) IMPLIED(y++; SET_ZN(y));
		OP(88) IMPLIED(y--; SET_ZN(y));
		OP(18) IMPLIED(carry = 0);
		OP(38) IMPLIED(carry = 1);
		OP(B8) IMPLIED(overflow = 0);
		OP(78) IMPLIED(rest |= FLAG_I);
		OP(D8) IMPLIED(rest &= ~FLAG_D);
		OP(EA) IMPLIED((void) 0);

		OP(48)
			bus = 0x100 | s--;
			ram[bus] = data = a;
			NEXT(1, 3);
		OP(68)
			bus = 0x100 | ++s;
			a = data = ram[bus];
			SET_ZN(a);
			NEXT(1, 4);
		OP(4C)
			// (One to itself waits for an interrupt: idleJump())
			if (ABS == pc) {
				goto leave;
			}
			bus = pc + 2;
			data = op[2];
			pc = ABS;
			NEXT(0, 3);
		OP(20)
			// (Code in RAM could be under the stack)
			if (code == ram) {
				goto leave;
			}
			ram[0x100 | s--] = (uint8_t) ((pc + 2) >> 8);
			ram[0x100 | s--] = (uint8_t) (pc + 2);
			bus = pc + 2;
			data = op[2];
			pc = ABS;
			NEXT(0, 6);
		OP(60) {
			unsigned const to = ram[0x100 | (uint8_t) (s + 1)] | ram[0x100 | (uint8_t) (s + 2)] << 8;
			LOAD(v, to);
			s += 2;
			bus = to;
			data = v;
			pc = (to + 1) & 0xFFFF;
			NEXT(0, 6);
		}
		OP(6C) {
			unsigned const at = ABS, high = (at & 0xFF00) | ((at + 1) & 0xFF);
			uint8_t low;
			LOAD(low, at);
			LOAD(v, high);
			bus = high;
			data = v;
			pc = low | v << 8;
			NEXT(0, 5);
		}

		OP(10) BRANCH(!(zn & 0x8080))
		OP(30) BRANCH(zn & 0x8080)
		OP(50) BRANCH(!overflow)
		OP(70) BRANCH(overflow)
		OP(90) BRANCH(!carry)
		OP(B0) BRANCH(carry)
		OP(D0) BRANCH(zn & 0xFF)
		OP(F0) BRANCH(!(zn & 0xFF))
leave:
	if (budget == nes->quietBudget) {
		return;
	}
	nes->quietBudget = budget;
	cpu->pc = (uint16_t) pc;
	cpu->a = a;
	cpu->x = x;
	cpu->y = y;
	cpu->s = s;
	cpu->p = rest | carry | overflow | (zn & 0xFF ? 0 : FLAG_Z) | (zn & 0x8080 ? FLAG_N : 0);
	cpu->addressBus = (uint16_t) bus;
	cpu->openBus = cpu->internalBus = data;
}

void cpuRun(struct NES* nes) {
	if (nes->quietBudget >= LONGEST_INSTRUCTION && !nes->cpu.opcodeSwap && !nes->cpu.jammed) {
		cpuBurst(nes);
	}
	cpuStep(nes);
}
