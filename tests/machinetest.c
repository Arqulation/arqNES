/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// machinetest [rom] [rounds] [seed]: how long a sprite DMA takes in every kind of CPU cycle, that DMA keeps in
// step with the APU over overclocked and fast-mode time, the $4017 rule (README, Known gaps), resets with DMA under way, and states: equal machines make equal ones, one loads
// and saves back as it was, and one with random bytes in the CPU's, APU's and DMA's fields does no harm
// (build with -fsanitize=address,undefined to see). The states are of the ROM given, or of a program that
// writes to the APU at random.

enum { PPU_FAST, PPU_BALANCED, PPU_EXACT, PPU_REFERENCE, PPUS };
enum { STATE_HEADER = 16, FRAMES = 6 };

static const char* const ppuNames[PPUS] = { "Fast", "Balanced", "Exact", "every clock" };
static uint8_t* rom;
static size_t romSize;
static uint64_t rng = 0x2A03;
static int failures;

static uint32_t next(void) {
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return (uint32_t) (rng >> 16);
}

static void check(bool ok, const char* what, int ppu, long long got) {
	if (!ok) {
		printf("FAIL %s, %s: %lld\n", what, ppuNames[ppu], got);
		failures++;
	}
}

// 16 KB of NROM: a table of random bytes, and a program that writes each to a random APU register
static void makeRom(void) {
	static const uint8_t program[] = {
		0x78, 0xA9, 0x80, 0x8D, 0x00, 0x20, 0xD8, 0x58, // SEI, LDA #$80, STA $2000, CLD, CLI
		0xBD, 0x00, 0xC1, 0x29, 0x1F, 0xA8, // LDA $C100,X, AND #$1F, TAY
		0xBD, 0x00, 0xC2, 0x99, 0x00, 0x40, 0xB9, 0x00, 0x40, // LDA $C200,X, STA $4000,Y, LDA $4000,Y
		0xA0, 0x60, 0x88, 0xD0, 0xFD, 0xE8, // LDY #$60, DEY, BNE -3, INX
		0x4C, 0x08, 0xC0, 0x40, // JMP $C008, RTI
	};
	romSize = 16 + 0x4000 + 0x2000;
	rom = calloc(1, romSize);
	memcpy(rom, "NES\x1A\1\1", 6);
	memcpy(rom + 16, program, sizeof(program));
	for (int i = 0x100; i < 0x300; i++) {
		rom[16 + i] = (uint8_t) next();
	}
	static const uint8_t vectors[6] = { 0x20, 0xC0, 0x00, 0xC0, 0x20, 0xC0 };
	memcpy(rom + 16 + 0x3FFA, vectors, sizeof(vectors));
}

static void start(struct NES* nes, int ppu) {
	static int16_t audio[8192];
	nesInit(nes);
	nes->audioOut = audio;
	nes->audioCapacity = 8192;
	nes->dotPpu = ppu == PPU_BALANCED;
	nes->exactPpu = ppu >= PPU_EXACT;
	nes->exactTiming = ppu == PPU_REFERENCE;
	if (!nesLoad(nes, rom, romSize)) {
		printf("UNSUPPORTED\n");
		exit(3);
	}
}


// Runs instructions from a place in RAM: as many as there are, or over and over for a number of cycles
static void run(struct NES* nes, const uint8_t* code, size_t size, int steps, uint64_t cycles) {
	cpuSettle(nes);
	nes->quietBudget = nes->quietGranted = 0;
	memcpy(nes->ram + 0x300, code, size);
	nes->cpu.pc = 0x300;
	nes->cpu.p |= 4;
	uint64_t const from = nes->cpu.cycles;
	do {
		cpuStep(nes);
		cpuSettle(nes);
	} while (--steps > 0 || nes->cpu.cycles - from < cycles);
	nesApuSync(nes);
}

#define RUN(nes, steps, cycles, ...) \
	run(nes, (const uint8_t[]) { __VA_ARGS__ }, sizeof((const uint8_t[]) { __VA_ARGS__ }), steps, cycles)

static void wait(struct NES* nes, uint64_t cycles) {
	RUN(nes, 0, cycles, 0x4C, 0x00, 0x03);
}

// The CPU is between two cycles: the switch is for the next
static void setFast(struct NES* nes, bool fast) {
	nes->cpuClock = 0;
	nesSetCpuFast(nes, fast);
	nes->cpuClock = nes->cpuPeriod;
}

enum { TIME_NORMAL, TIME_OVERCLOCKED, TIME_FAST, TIMES };

// STA $4014 and a NOP, starting on either half of the APU's clock
static void spriteDmaTest(int ppu, int time, int half) {
	static struct NES nes;
	static const char* const names[TIMES] = { "sprite DMA", "sprite DMA, overclocked", "sprite DMA, fast CPU" };
	start(&nes, ppu);
	wait(&nes, 1000);
	if ((nes.cpu.cycles & 1) != (unsigned) half) {
		RUN(&nes, 1, 0, 0xA5, 0x00);
	}
	for (int i = 0; i < 256; i++) {
		nes.ram[0x200 + i] = (uint8_t) (i ^ 0x5A);
	}
	if (time == TIME_FAST) {
		setFast(&nes, true);
	} else if (time == TIME_OVERCLOCKED) {
		nes.overclockTicks = 1 << 20;
	}
	uint64_t const cycles = nes.cpu.cycles, apu = nes.apu.cycles, clock = nes.masterClock;
	RUN(&nes, 3, 0, 0xA9, 0x02, 0x8D, 0x14, 0x40, 0xEA);
	int const passed = (int) (nes.cpu.cycles - cycles), apuPassed = (int) (nes.apu.cycles - apu);
	// Six cycles, then the halted one: a get means a cycle more to wait for the next
	int const dma = (cycles + 7) & 1 ? 514 : 513;
	check(passed == 2 + 4 + 2 + dma, names[time], ppu, passed - 8);
	int const apuDue = time == TIME_NORMAL ? passed : time == TIME_FAST ? (passed + 2) / 3 : 0;
	check(apuPassed == apuDue, "APU cycles over a sprite DMA", ppu, apuPassed);
	check(nes.masterClock - clock == (uint64_t) passed * nes.cpuPeriod, "master clocks", ppu, (long long) (nes.masterClock - clock));
	check(nes.ppuTick + nes.ppuLag == nes.masterClock, "the PPU's clock", ppu, nes.ppuLag);
	for (int i = 0; i < 256; i++) {
		if ((i & 3) != 2 && nes.ppu.oam[i] != (uint8_t) (i ^ 0x5A)) {
			check(false, "sprite DMA's bytes, first wrong", ppu, i);
			break;
		}
	}
	nesFree(&nes);
}

// Which half of the APU's clock the CPU's next cycle is, once everything before it has run
static bool nextIsGet(const struct NES* nes) {
	return nes->apu.cycles & 1;
}

// Overclocked frames, with sprite DMAs one after another, so that some run into the extra time and some out
// of it. Each takes 513 cycles, or 514 if it halts the CPU in a get.
static void overclockSpriteTest(int ppu, int lines, bool postRender) {
	static struct NES nes;
	start(&nes, ppu);
	nes.overclockLines = lines;
	nes.overclockPostRender = postRender;
	bool before = false, into = false, outOf = false;
	RUN(&nes, 1, 0, 0xA9, 0x02);
	uint64_t const end = nes.cpu.cycles + 12 * 30000;
	while (nes.cpu.cycles < end) {
		// A cycle more or less between them moves them over both halves and along the extra time's ends
		RUN(&nes, 1, 0, 0xA5, 0x00);
		if (next() & 1) {
			RUN(&nes, 1, 0, 0xEA);
		}
		bool const extra = nes.overclockTicks > 0, get = nextIsGet(&nes);
		uint64_t const cycles = nes.cpu.cycles;
		RUN(&nes, 2, 0, 0x8D, 0x14, 0x40, 0xEA);
		int const dma = (int) (nes.cpu.cycles - cycles) - 6;
		bool const extraAfter = nes.overclockTicks > 0;
		check(dma == 513 || dma == 514, "a sprite DMA in overclocked frames", ppu, dma);
		if (!extra) {
			// Four cycles, then the halted one
			check(dma == 513 + get, "a sprite DMA out of step with the APU", ppu, dma);
		}
		into |= !extra && extraAfter;
		outOf |= extra && !extraAfter;
		before |= !extra && !extraAfter;
	}
	check(before && into && outOf, "sprite DMAs over both ends of the extra time", ppu, before | into << 1 | outOf << 2);
	nesFree(&nes);
}

// A looped sample over overclocked frames or after fast-mode time, under a program that only reads. A byte's
// DMA is asked for in a put and the CPU halts at once, so each takes 4 cycles; 3 would be the other half.
static void samplePhaseTest(int ppu, int lines, int fastSteps) {
	static struct NES nes;
	start(&nes, ppu);
	nes.overclockLines = lines;
	if (fastSteps) {
		setFast(&nes, true);
		for (int i = 0; i < fastSteps; i++) {
			RUN(&nes, 1, 0, 0xEA);
		}
		setFast(&nes, false);
	}
	RUN(&nes, 6, 600, 0xA9, 0x4F, 0x8D, 0x10, 0x40, 0x8D, 0x13, 0x40, 0xA9, 0x10, 0x8D, 0x15, 0x40, 0x4C, 0x0D, 0x03);
	int bytes = 0, wrong = 0;
	uint64_t const end = nes.cpu.cycles + 5 * 30000;
	while (nes.cpu.cycles < end) {
		uint64_t const cycles = nes.cpu.cycles;
		RUN(&nes, 1, 0, 0xA5, 0x00);
		int const dma = (int) (nes.cpu.cycles - cycles) - 3;
		bytes += dma > 0;
		wrong += dma != 0 && dma != 4;
	}
	check(bytes > 250, "a looped sample's bytes", ppu, bytes);
	check(!wrong, fastSteps ? "sample DMAs out of step after fast mode" : "sample DMAs out of step in overclocked frames", ppu, wrong);
	nesFree(&nes);
}

// $4015 into $10
#define STATUS 0xAD, 0x15, 0x40, 0x85, 0x10

static void frameIrqTest(int ppu) {
	static struct NES nes;
	start(&nes, ppu);
	for (int reset = 0; reset < 2; reset++) {
		wait(&nes, 100000);
		check(!(nes.cpu.irqLine & IRQ_FRAME), "a frame IRQ before any $4017 write", ppu, reset);
		RUN(&nes, 2, 0, STATUS);
		check((nes.ram[0x10] & 0x40) != 0, "$4015 without the frame flag", ppu, reset);
		RUN(&nes, 2, 0, STATUS);
		check(!(nes.ram[0x10] & 0x40), "the frame flag after a read", ppu, reset);
		nesReset(&nes, false);
	}
	RUN(&nes, 2, 0, 0xA9, 0x00, 0x8D, 0x17, 0x40);
	for (int reset = 0; reset < 2; reset++) {
		wait(&nes, 30000);
		check((nes.cpu.irqLine & IRQ_FRAME) != 0, "no frame IRQ after a $4017 write", ppu, reset);
		nesReset(&nes, false);
		check(!nes.cpu.irqLine, "an IRQ kept over a reset", ppu, nes.cpu.irqLine);
	}
	nesFree(&nes);
}

// The program's first $4017 write with the frame flag up already, on either half of the APU's clock. The flag
// stays through $00 and $80, so the line comes on with the write and goes with a read of $4015; $40 clears it.
static void firstWriteTest(int ppu, uint8_t value, int half) {
	static struct NES nes;
	start(&nes, ppu);
	wait(&nes, 40000);
	if (nextIsGet(&nes) != half) {
		RUN(&nes, 1, 0, 0xA5, 0x00);
	}
	check(!(nes.cpu.irqLine & IRQ_FRAME), "a frame IRQ before the first $4017 write", ppu, value);
	RUN(&nes, 2, 0, 0xA9, value, 0x8D, 0x17, 0x40);
	bool const line = nes.cpu.irqLine & IRQ_FRAME;
	check(line == !(value & 0x40), "the IRQ line at the first $4017 write, wrong after", ppu, value);
	RUN(&nes, 2, 0, STATUS);
	check((nes.ram[0x10] & 0x40) == (value & 0x40 ? 0 : 0x40), "the frame flag after the first $4017 write", ppu, value);
	check(!(nes.cpu.irqLine & IRQ_FRAME), "the IRQ line after a $4015 read", ppu, value);
	wait(&nes, 40000);
	check(((nes.cpu.irqLine & IRQ_FRAME) != 0) == !value, "the IRQ line a frame after the first $4017 write", ppu, value);
	nesFree(&nes);
}

static void resetTest(int ppu) {
	static struct NES nes, fresh;
	start(&nes, ppu);
	start(&fresh, ppu);
	// A long sample at the fastest rate, stopped by a soft reset
	RUN(&nes, 6, 5000, 0xA9, 0x0F, 0x8D, 0x10, 0x40, 0x8D, 0x13, 0x40, 0xA9, 0x10, 0x8D, 0x15, 0x40, 0x4C, 0x0D, 0x03);
	check(nes.apu.dmc.reading, "a sample playing", ppu, 0);
	nesReset(&nes, false);
	wait(&nes, 5000);
	RUN(&nes, 2, 0, STATUS);
	check(!(nes.ram[0x10] & 0x9F) && !nes.apu.dmc.reading, "a sample after a soft reset", ppu, nes.ram[0x10]);
	// Another, and a sprite DMA asked for, when the power goes: nothing is left of either
	RUN(&nes, 4, 3000, 0xA9, 0x1F, 0x8D, 0x13, 0x40, 0x8D, 0x15, 0x40, 0x4C, 0x08, 0x03);
	RUN(&nes, 1, 0, 0x8D, 0x14, 0x40);
	check(nes.dma.spriteAsked, "a sprite DMA waiting", ppu, 0);
	nesReset(&nes, true);
	nesReset(&fresh, true);
	cpuSettle(&nes);
	cpuSettle(&fresh);
	check(!memcmp(&nes.dma, &fresh.dma, sizeof(nes.dma)), "the DMA after a hard reset", ppu, 0);
	check(!memcmp(&nes.apu, &fresh.apu, offsetof(struct Apu, lastMix)), "the APU after a hard reset", ppu, 0);
	check(nes.cpu.cycles == 7 && nes.cpu.cycles == fresh.cpu.cycles, "cycles of a hard reset", ppu, (long long) nes.cpu.cycles);
	nesFree(&nes);
	nesFree(&fresh);
}

// The first byte at which two states differ, or -1
static long long differs(const uint8_t* a, const uint8_t* b, size_t size) {
	for (size_t i = 0; i < size; i++) {
		if (a[i] != b[i]) {
			return (long long) i - STATE_HEADER;
		}
	}
	return -1;
}

static void stateTest(int ppu, int rounds) {
	static struct NES a, b, other;
	start(&a, ppu);
	start(&b, ppu);
	start(&other, ppu);
	size_t const size = nesStateSize(&a);
	uint8_t* states[3];
	for (int i = 0; i < 3; i++) {
		states[i] = malloc(size);
	}
	for (int frame = 0; frame < 120; frame++) {
		a.pads[0] = b.pads[0] = other.pads[0] = frame % 40 < 4 ? 8 : (uint8_t) (frame / 8);
		nesRunFrame(&a);
		nesRunFrame(&b);
		nesSaveState(&a, states[0], size);
		nesSaveState(&b, states[1], size);
		long long at = differs(states[0], states[1], size);
		check(at < 0, "equal machines' states, first byte", ppu, at);
		// Another machine takes it over every few frames, and goes on as the one it came from
		if (frame % 8 == 0) {
			check(nesLoadState(&other, states[0], size), "its own state refused", ppu, frame);
		} else {
			nesRunFrame(&other);
		}
		nesSaveState(&other, states[2], size);
		at = differs(states[0], states[2], size);
		check(at < 0, "a loaded machine's state, first byte", ppu, at);
		if (failures) {
			break;
		}
	}
	int refused = 0;
	for (int round = 0; round < rounds; round++) {
		if (round % 16 == 0) {
			nesRunFrame(&a);
			nesSaveState(&a, states[0], size);
		}
		memcpy(states[1], states[0], size);
		struct { size_t at, size; } const parts[] = {
			{ offsetof(struct NES, cpu), sizeof(a.cpu) }, { offsetof(struct NES, apu), sizeof(a.apu) },
			{ offsetof(struct NES, dma), sizeof(a.dma) }, { offsetof(struct NES, apuPending), 2 * sizeof(int) },
		};
		// A few bytes, or nearly all
		uint32_t const rare = round & 1 ? 1 : 1 + next() % 64;
		for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
			for (size_t n = 0; n < parts[i].size; n++) {
				if (next() % rare == 0) {
					states[1][STATE_HEADER + parts[i].at + n] = (uint8_t) next();
				}
			}
		}
		// The counts that must fit the rest of the machine, near enough to pass now and then
		uint64_t const apuCycles = a.apu.cycles + next() % 4, cycles = next() % 8 ? a.cpu.cycles + next() % 2 : UINT64_MAX;
		int const owed[2] = { (int) (next() % (1 << next() % 21)), (int) (next() % (1 << next() % 21)) };
		memcpy(states[1] + STATE_HEADER + offsetof(struct NES, apu.cycles), &apuCycles, 8);
		memcpy(states[1] + STATE_HEADER + offsetof(struct NES, cpu.cycles), &cycles, 8);
		memcpy(states[1] + STATE_HEADER + offsetof(struct NES, apuPending), owed, sizeof(owed));
		if (!nesLoadState(&b, states[1], size)) {
			refused++;
			continue;
		}
		for (int frame = 0; frame < FRAMES; frame++) {
			// What it saves loads as it is: the ranges hold for whatever came in
			nesSaveState(&b, states[1], size);
			check(nesLoadState(&other, states[1], size), "a run's own state refused", ppu, round);
			nesSaveState(&other, states[2], size);
			long long const at = differs(states[1], states[2], size);
			check(at < 0, "a bad state's machine saved again, first byte", ppu, at);
			nesRunFrame(&b);
		}
	}
	printf("%s: %d bad states run, %d refused\n", ppuNames[ppu], rounds - refused, refused);
	for (int i = 0; i < 3; i++) {
		free(states[i]);
	}
	nesFree(&a);
	nesFree(&b);
	nesFree(&other);
}

int main(int argc, char** argv) {
	int const rounds = argc > 2 ? atoi(argv[2]) : 200;
	rng = argc > 3 ? strtoull(argv[3], NULL, 0) * 0x9E3779B97F4A7C15u + 1 : rng;
	makeRom();
	for (int ppu = 0; ppu < PPUS; ppu++) {
		for (int time = 0; time < TIMES; time++) {
			spriteDmaTest(ppu, time, 0);
			spriteDmaTest(ppu, time, 1);
		}
		for (int lines = 1; lines <= 8; lines++) {
			overclockSpriteTest(ppu, lines, lines & 4);
			samplePhaseTest(ppu, lines, 0);
			samplePhaseTest(ppu, 0, lines);
		}
		samplePhaseTest(ppu, 0, 0);
		frameIrqTest(ppu);
		for (int half = 0; half < 2; half++) {
			firstWriteTest(ppu, 0x00, half);
			firstWriteTest(ppu, 0x80, half);
			firstWriteTest(ppu, 0x40, half);
		}
		resetTest(ppu);
	}
	if (argc > 1) {
		FILE* f = fopen(argv[1], "rb");
		if (!f) {
			return 2;
		}
		fseek(f, 0, SEEK_END);
		romSize = (size_t) ftell(f);
		rewind(f);
		rom = realloc(rom, romSize);
		romSize = fread(rom, 1, romSize, f);
		fclose(f);
	}
	for (int ppu = 0; ppu < PPUS && !failures; ppu++) {
		stateTest(ppu, rounds);
	}
	free(rom);
	printf(failures ? "%d FAILED\n" : "PASS\n", failures);
	return failures != 0;
}
