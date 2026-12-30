/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"
#include "boards/board.h"
#include "par.h"

// The 2A03's 6502: every access is a CPU cycle. An interrupt is taken after an instruction whose
// second-to-last cycle saw it.

enum { FLAG_C = 1, FLAG_Z = 2, FLAG_I = 4, FLAG_D = 8, FLAG_B = 16, FLAG_U = 32, FLAG_V = 64, FLAG_N = 128 };

// The half-dot PPU through lag master clocks: a dot's full step on its first clock, the half step on its third
static void exactCatchUp(struct NES* nes, int lag) {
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

// Whole instructions while nothing but the CPU has anything to do: with the longest one's cycles left in the
// quiet budget, each needs one look at it, not one per access, and the registers stay out of memory. Only RAM
// and program ROM nobody watches are touched here. An instruction that wants anything else, or could let an
// interrupt in, is left for cpuStep() before any of it has run.
enum { QUIET_LONGEST = 8 };

static __attribute__((noinline)) void cpuRunQuiet(struct NES* nes) {
	struct Cpu* cpu = &nes->cpu;
	uint8_t* const ram = nes->ram;
	unsigned const watched = nes->readHooks | nes->cheatPages | 0x3F;
	int budget = nes->quietBudget;
	unsigned pc = cpu->pc, a = cpu->a, x = cpu->x, y = cpu->y, s = cpu->s;
	// The flags apart: N is bit 7 of n, Z is z == 0, C is 0 or 1, V is 0 or not
	unsigned rest = cpu->p, n = rest, z = ~rest & FLAG_Z, c = rest & FLAG_C, v = rest & FLAG_V;
	unsigned busAddress = cpu->addressBus, bus = cpu->openBus;
	unsigned opcode, lo, address, value;
	const uint8_t* code;

#define PLAIN(at, into) \
	if ((at) < 0x0800) { \
		into = ram[at]; \
	} else if (!(watched >> ((at) >> 12) & 1) && nes->prgPages[(at) >> 12]) { \
		into = nes->prgPages[(at) >> 12][(at) & 0xFFF]; \
	} else { \
		goto leave; \
	}
#define DONE(cycles, at, seen) { budget -= (cycles); busAddress = (at); bus = (seen); break; }
// The addressing modes: the address, or out before anything has changed
#define ZP address = code[1]
#define ZPX(i) address = (code[1] + (i)) & 0xFF
#define ABS address = code[1] | code[2] << 8
#define ABSX(i, always) \
	lo = code[1] + (i); \
	address = (lo + (code[2] << 8)) & 0xFFFF; \
	extra = lo >> 8; \
	if (extra || (always)) { \
		unsigned const early = code[2] << 8 | (lo & 0xFF); \
		PLAIN(early, value); \
	}
#define INDX \
	lo = (code[1] + x) & 0xFF; \
	address = ram[lo] | ram[(lo + 1) & 0xFF] << 8
#define INDY(always) \
	lo = ram[code[1]] + y; \
	value = ram[(code[1] + 1) & 0xFF]; \
	address = (lo + (value << 8)) & 0xFFFF; \
	extra = lo >> 8; \
	if (extra || (always)) { \
		unsigned const early = value << 8 | (lo & 0xFF); \
		PLAIN(early, value); \
	}
#define ZN(r) n = z = (r)
#define ORA a |= value; ZN(a)
#define AND a &= value; ZN(a)
#define EOR a ^= value; ZN(a)
#define ADC { \
	unsigned const sum = a + value + c; \
	v = ~(a ^ value) & (a ^ sum) & 0x80; \
	c = sum >> 8; \
	a = sum & 0xFF; \
	ZN(a); \
}
#define SBC value ^= 0xFF; ADC; value ^= 0xFF
#define COMPARE(r) c = (r) >= value; ZN(((r) - value) & 0xFF)
#define CMP COMPARE(a)
#define CPX COMPARE(x)
#define CPY COMPARE(y)
#define LDA a = value; ZN(a)
#define LDX x = value; ZN(x)
#define LDY y = value; ZN(y)
#define BIT z = a & value; n = value; v = value & 0x40
#define ASL c = value >> 7; value = value << 1 & 0xFF; ZN(value)
#define LSR c = value & 1; value >>= 1; ZN(value)
#define ROL { unsigned const in = c; c = value >> 7; value = (value << 1 | in) & 0xFF; ZN(value); }
#define ROR { unsigned const in = c << 7; c = value & 1; value = value >> 1 | in; ZN(value); }
#define INC value = (value + 1) & 0xFF; ZN(value)
#define DEC value = (value - 1) & 0xFF; ZN(value)
#define READ_IMMEDIATE(op) value = code[1]; op; DONE(2, pc - 1, value)
#define READ_AT(op, cycles) PLAIN(address, value); op; DONE(cycles, address, value)
#define WRITE_AT(r, cycles) if (address >= 0x0800) goto leave; ram[address] = (uint8_t) (r); DONE(cycles, address, r)
#define CHANGE_AT(op, cycles) \
	if (address >= 0x0800) goto leave; \
	value = ram[address]; \
	op; \
	ram[address] = (uint8_t) value; \
	DONE(cycles, address, value)
#define ON_ONE_BYTE(what) what; DONE(2, pc, code[1])
#define BRANCH(taken) \
	if (taken) { \
		unsigned const to = (pc + (int8_t) code[1]) & 0xFFFF; \
		if ((to ^ pc) & 0xFF00) { \
			address = (pc & 0xFF00) | (to & 0xFF); \
			value = code[2 - (int) (pc & 0xFF) + (int) (to & 0xFF)]; \
			pc = to; \
			DONE(4, address, value); \
		} \
		address = pc; \
		pc = to; \
		DONE(3, address, code[2]); \
	} \
	DONE(2, pc - 1, code[1])

	while (budget >= QUIET_LONGEST) {
		unsigned const start = pc;
		unsigned extra;
		// The instruction and the byte after it on one page
		if ((pc & 0xFFF) > 0xFFC) {
			goto leave;
		}
		if (__builtin_expect(!(watched >> (pc >> 12) & 1), 1)) {
			code = nes->prgPages[pc >> 12];
			if (!code) {
				goto leave;
			}
			code += pc & 0xFFF;
		} else if (pc < 0x07FD) {
			code = ram + pc;
		} else {
			goto leave;
		}
		opcode = code[0];
		switch (opcode) {
#define READS(op, imm, zp, zpx, ab, abx, aby, inx, iny) \
		case imm: pc += 2; READ_IMMEDIATE(op); \
		case zp: pc += 2; ZP; value = ram[address]; op; DONE(3, address, value); \
		case zpx: pc += 2; ZPX(x); value = ram[address]; op; DONE(4, address, value); \
		case ab: ABS; pc += 3; READ_AT(op, 4); \
		case abx: ABSX(x, false); pc += 3; READ_AT(op, 4 + extra); \
		case aby: ABSX(y, false); pc += 3; READ_AT(op, 4 + extra); \
		case inx: INDX; pc += 2; READ_AT(op, 6); \
		case iny: INDY(false); pc += 2; READ_AT(op, 5 + extra)
		READS(ORA, 0x09, 0x05, 0x15, 0x0D, 0x1D, 0x19, 0x01, 0x11);
		READS(AND, 0x29, 0x25, 0x35, 0x2D, 0x3D, 0x39, 0x21, 0x31);
		READS(EOR, 0x49, 0x45, 0x55, 0x4D, 0x5D, 0x59, 0x41, 0x51);
		READS(ADC, 0x69, 0x65, 0x75, 0x6D, 0x7D, 0x79, 0x61, 0x71);
		READS(SBC, 0xE9, 0xE5, 0xF5, 0xED, 0xFD, 0xF9, 0xE1, 0xF1);
		READS(CMP, 0xC9, 0xC5, 0xD5, 0xCD, 0xDD, 0xD9, 0xC1, 0xD1);
		READS(LDA, 0xA9, 0xA5, 0xB5, 0xAD, 0xBD, 0xB9, 0xA1, 0xB1);
		case 0xE0: pc += 2; READ_IMMEDIATE(CPX);
		case 0xE4: pc += 2; ZP; READ_AT(CPX, 3);
		case 0xEC: ABS; pc += 3; READ_AT(CPX, 4);
		case 0xC0: pc += 2; READ_IMMEDIATE(CPY);
		case 0xC4: pc += 2; ZP; READ_AT(CPY, 3);
		case 0xCC: ABS; pc += 3; READ_AT(CPY, 4);
		case 0x24: pc += 2; ZP; READ_AT(BIT, 3);
		case 0x2C: ABS; pc += 3; READ_AT(BIT, 4);
		case 0xA2: pc += 2; READ_IMMEDIATE(LDX);
		case 0xA6: pc += 2; ZP; READ_AT(LDX, 3);
		case 0xB6: pc += 2; ZPX(y); READ_AT(LDX, 4);
		case 0xAE: ABS; pc += 3; READ_AT(LDX, 4);
		case 0xBE: ABSX(y, false); pc += 3; READ_AT(LDX, 4 + extra);
		case 0xA0: pc += 2; READ_IMMEDIATE(LDY);
		case 0xA4: pc += 2; ZP; READ_AT(LDY, 3);
		case 0xB4: pc += 2; ZPX(x); READ_AT(LDY, 4);
		case 0xAC: ABS; pc += 3; READ_AT(LDY, 4);
		case 0xBC: ABSX(x, false); pc += 3; READ_AT(LDY, 4 + extra);

		case 0x85: pc += 2; ZP; WRITE_AT(a, 3);
		case 0x95: pc += 2; ZPX(x); WRITE_AT(a, 4);
		case 0x8D: ABS; pc += 3; WRITE_AT(a, 4);
		case 0x9D: ABSX(x, true); pc += 3; WRITE_AT(a, 5);
		case 0x99: ABSX(y, true); pc += 3; WRITE_AT(a, 5);
		case 0x81: INDX; pc += 2; WRITE_AT(a, 6);
		case 0x91: INDY(true); pc += 2; WRITE_AT(a, 6);
		case 0x86: pc += 2; ZP; WRITE_AT(x, 3);
		case 0x96: pc += 2; ZPX(y); WRITE_AT(x, 4);
		case 0x8E: ABS; pc += 3; WRITE_AT(x, 4);
		case 0x84: pc += 2; ZP; WRITE_AT(y, 3);
		case 0x94: pc += 2; ZPX(x); WRITE_AT(y, 4);
		case 0x8C: ABS; pc += 3; WRITE_AT(y, 4);

#define CHANGES(op, zp, zpx, ab, abx) \
		case zp: pc += 2; ZP; CHANGE_AT(op, 5); \
		case zpx: pc += 2; ZPX(x); CHANGE_AT(op, 6); \
		case ab: ABS; pc += 3; CHANGE_AT(op, 6); \
		case abx: ABSX(x, true); pc += 3; CHANGE_AT(op, 7)
		CHANGES(ASL, 0x06, 0x16, 0x0E, 0x1E);
		CHANGES(LSR, 0x46, 0x56, 0x4E, 0x5E);
		CHANGES(ROL, 0x26, 0x36, 0x2E, 0x3E);
		CHANGES(ROR, 0x66, 0x76, 0x6E, 0x7E);
		CHANGES(INC, 0xE6, 0xF6, 0xEE, 0xFE);
		CHANGES(DEC, 0xC6, 0xD6, 0xCE, 0xDE);
		case 0x0A: pc++; value = a; ASL; ON_ONE_BYTE(a = value);
		case 0x4A: pc++; value = a; LSR; ON_ONE_BYTE(a = value);
		case 0x2A: pc++; value = a; ROL; ON_ONE_BYTE(a = value);
		case 0x6A: pc++; value = a; ROR; ON_ONE_BYTE(a = value);

		case 0xAA: pc++; ON_ONE_BYTE(ZN(x = a));
		case 0x8A: pc++; ON_ONE_BYTE(ZN(a = x));
		case 0xA8: pc++; ON_ONE_BYTE(ZN(y = a));
		case 0x98: pc++; ON_ONE_BYTE(ZN(a = y));
		case 0xBA: pc++; ON_ONE_BYTE(ZN(x = s));
		case 0x9A: pc++; ON_ONE_BYTE(s = x);
		case 0xE8: pc++; ON_ONE_BYTE(ZN(x = (x + 1) & 0xFF));
		case 0xCA: pc++; ON_ONE_BYTE(ZN(x = (x - 1) & 0xFF));
		case 0xC8: pc++; ON_ONE_BYTE(ZN(y = (y + 1) & 0xFF));
		case 0x88: pc++; ON_ONE_BYTE(ZN(y = (y - 1) & 0xFF));
		case 0x18: pc++; ON_ONE_BYTE(c = 0);
		case 0x38: pc++; ON_ONE_BYTE(c = 1);
		case 0x78: pc++; ON_ONE_BYTE(rest |= FLAG_I);
		case 0xB8: pc++; ON_ONE_BYTE(v = 0);
		case 0xD8: pc++; ON_ONE_BYTE(rest &= ~FLAG_D);
		case 0xF8: pc++; ON_ONE_BYTE(rest |= FLAG_D);
		case 0xEA: pc++; ON_ONE_BYTE((void) 0);

#define FLAGS ((rest & (FLAG_I | FLAG_D | FLAG_B | FLAG_U)) | (n & FLAG_N) | (z ? 0 : FLAG_Z) | c | (v ? FLAG_V : 0))
		case 0x48: pc++; address = 0x100 | s; ram[address] = (uint8_t) a; s = (s - 1) & 0xFF; DONE(3, address, a);
		case 0x08:
			pc++;
			address = 0x100 | s;
			value = FLAGS | FLAG_B | FLAG_U;
			ram[address] = (uint8_t) value;
			s = (s - 1) & 0xFF;
			DONE(3, address, value);
		case 0x68: pc++; s = (s + 1) & 0xFF; address = 0x100 | s; a = ram[address]; ZN(a); DONE(4, address, a);

		case 0x4C:
			address = code[1] | code[2] << 8;
			// (one to itself is cpuStep()'s to skip)
			if (address == start) {
				goto leave;
			}
			pc = address;
			DONE(3, start + 2, code[2]);
		case 0x6C:
			ABS;
			PLAIN(address, lo);
			address = (address & 0xFF00) | ((address + 1) & 0xFF);
			PLAIN(address, value);
			pc = lo | value << 8;
			DONE(5, address, value);
		case 0x20:
			lo = code[1];
			ram[0x100 | s] = (uint8_t) ((pc + 2) >> 8);
			s = (s - 1) & 0xFF;
			ram[0x100 | s] = (uint8_t) (pc + 2);
			s = (s - 1) & 0xFF;
			// (the high byte is read last: code on the stack may have just been written over)
			value = code[2];
			pc = lo | value << 8;
			DONE(6, start + 2, value);
		case 0x60:
			address = ram[0x100 | ((s + 1) & 0xFF)] | ram[0x100 | ((s + 2) & 0xFF)] << 8;
			PLAIN(address, value);
			s = (s + 2) & 0xFF;
			pc = (address + 1) & 0xFFFF;
			DONE(6, address, value);

		case 0x10: pc += 2; BRANCH(!(n & 0x80));
		case 0x30: pc += 2; BRANCH(n & 0x80);
		case 0x50: pc += 2; BRANCH(!v);
		case 0x70: pc += 2; BRANCH(v);
		case 0x90: pc += 2; BRANCH(!c);
		case 0xB0: pc += 2; BRANCH(c);
		case 0xD0: pc += 2; BRANCH(z);
		case 0xF0: pc += 2; BRANCH(!z);
		default:
			goto leave;
		}
		continue;
	leave:
		pc = start;
		break;
	}
	if (budget == nes->quietBudget) {
		return;
	}
	cpu->pc = (uint16_t) pc;
	cpu->a = (uint8_t) a;
	cpu->x = (uint8_t) x;
	cpu->y = (uint8_t) y;
	cpu->s = (uint8_t) s;
	cpu->p = (uint8_t) FLAGS;
	cpu->addressBus = (uint16_t) busAddress;
	cpu->openBus = cpu->internalBus = (uint8_t) bus;
	nes->quietBudget = budget;
}

// An instruction, and before it as many as can run quietly
void cpuRun(struct NES* nes) {
	if (nes->quietBudget >= QUIET_LONGEST && !nes->cpu.opcodeSwap && !nes->cpu.jammed) {
		cpuRunQuiet(nes);
	}
	cpuStep(nes);
}

void cpuSettle(struct NES* nes) {
	quietSettle(nes);
}
