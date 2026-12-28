/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"
#include "sn76489.h"
#include "z80.h"

// A bootleg VS. System board (its hardware after MAME's vsnes.cpp, by Pierpaolo Prazzoli and others, and
// Kevin Horton's schematics as told there). Its CPU is a plain 6502 without the 2A03's sound: a write to
// $4000-$400F is latched and raises the NMI of a Z80, which turns it into sound on two SN76489s. The
// PPU sees the first 8 KB of CHR ROM and the CPU's reads through $2007 the second, so nothing banks it.
//
// The Z80's memory by its address bits 13 and 14: its 8 KB ROM, its 2 KB of RAM, the latched data
// (reading it lowers its IRQ), and the latched address (an even read lets the 6502 go on) or, written,
// the sound chips: bit 0 the first, bit 1 the second, bit 2 low to write.
//
// The board halts the 6502 until the Z80 has the byte. Here the Z80 runs that far at once, and what it
// used comes off its time after.
//
// The board's frame has 280 lines, 40 of them blank, of 126 CPU cycles each at 2 MHz, and no sprite DMA,
// so the game copies its sprites by hand. The console's CPU here gets that time in vblank from 24 more
// lines; the picture's lines, and the 60 frames a second (the board's 56.7), stay the console's.
struct Bootleg {
	struct Z80 cpu;
	struct Sn76489 psg[2];
	uint8_t volume[2][4];
	uint8_t address, data;
	bool nmi, irq;
	// The line the 6502's data was last read on, whose bit 6 holds the IRQ off
	uint8_t line, latchedLine;
	// The board's 2 MHz clock from the console's, the Z80's clocks to spare, and the sound chips' steps
	uint32_t clock;
	int32_t spare;
	uint8_t steps;
};

// The board whose Z80 is running
static struct NES* on;
static struct Bootleg* board;

static uint8_t z80Bus(uint16_t address) {
	switch ((address >> 13) & 3) {
	case 0:
		return on->cart.prg[0x8000 | (address & 0x1FFF)];
	case 1:
		return on->cart.wram[0x2000 | (address & 0x7FF)];
	case 2:
		board->latchedLine = board->line;
		board->irq = false;
		return board->data;
	}
	if (!(address & 1)) {
		board->nmi = false;
	}
	return 0xF0 | board->address;
}

#define SN76489_NAME(x) bootlegPsg##x
#define SN76489_TI 1
#include "sn76489.inc"

static void z80BusWrite(uint16_t address, uint8_t value) {
	switch ((address >> 13) & 3) {
	case 1:
		on->cart.wram[0x2000 | (address & 0x7FF)] = value;
		break;
	case 3:
		for (int i = 0; i < 2 && !(address & 4); i++) {
			if (address & (1 << i)) {
				bootlegPsgWrite(&board->psg[i], value);
			}
		}
		break;
	}
}

static uint8_t z80Port(uint16_t address) {
	(void) address;
	return 0xFF;
}

#define z80 board->cpu
#define Z80_STEP(clocks) (board->spare -= (clocks))
#define Z80_READ(address) z80Bus(address)
#define Z80_FETCH(address) z80Bus(address)
#define Z80_WRITE(address, data) z80BusWrite(address, data)
#define Z80_IN(address) z80Port(address)
#define Z80_OUT(address, data) ((void) (address), (void) (data))
#include "z80.inc"

static void bootlegStep(void) {
	if (!(board->irq && z80Irq(0xFF))) {
		z80Instruction();
	}
}

static bool bootlegSound(struct NES* nes, uint16_t address, uint8_t value) {
	if (address >= 0x4010) {
		// Nothing there, nor at $4014 the sprite DMA; the controllers' ports are the console's
		return address != 0x4016;
	}
	// The line and the Z80 as they are at this write
	nesPpuSync(nes);
	nesBoardSync(nes);
	on = nes;
	board = STATE(Bootleg);
	board->address = address & 0x0F;
	board->data = value;
	board->nmi = true;
	z80Nmi();
	for (int guard = 0; board->nmi && guard < 1000; guard++) {
		z80Instruction();
	}
	board->nmi = false;
	return true;
}

static int32_t bootlegLevel(const struct Bootleg* b) {
	// 2 dB a step; a channel at its loudest is as loud as the console's pulse at its loudest
	static const uint16_t levels[16] = { 5950, 4726, 3754, 2982, 2369, 1882, 1495, 1187, 943, 749, 595, 473, 375, 298, 237, 0 };
	int32_t sum = 0;
	for (int i = 0; i < 8; i++) {
		sum += levels[b->volume[i >> 2][i & 3] & 15];
	}
	return sum;
}

// The Z80 and the sound chips through cycles CPU cycles, from one thing the board's clock does to the next
static void bootlegCycles(struct NES* nes, int cycles) {
	enum { CPU_HZ = 1789773, BOARD_HZ = 2000000 };
	struct Bootleg* b = STATE(Bootleg);
	on = nes;
	board = b;
	cartLevelsStart(nes, cycles);
	uint64_t const start = b->clock, end = start + (uint64_t) cycles * BOARD_HZ;
	int const clocks = (int) (end / CPU_HZ);
	int32_t level = bootlegLevel(b);
	int put = 0;
	for (int clock = 0; clock < clocks;) {
		// To the Z80's next instruction or the chips' next step
		int const z80At = 1 - b->spare, chipsAt = 8 - (b->steps & 7);
		int n = z80At < chipsAt ? z80At : chipsAt;
		if (n > clocks - clock) {
			n = clocks - clock;
		}
		clock += n;
		b->spare += n;
		b->steps = (uint8_t) (b->steps + n);
		if (b->spare > 0) {
			bootlegStep();
		}
		// The first chip on 2 MHz and the second on 4 MHz, 16 clocks a step
		if (n == chipsAt) {
			bootlegPsgClock(&b->psg[1], b->volume[1]);
			if (!(b->steps & 15)) {
				bootlegPsgClock(&b->psg[0], b->volume[0]);
			}
			int32_t const now = bootlegLevel(b);
			if (now != level) {
				// Heard from the CPU cycle this clock is in
				int const before = (int) (((uint64_t) clock * CPU_HZ - start + BOARD_HZ - 1) / BOARD_HZ) - 1;
				if (before > put) {
					cartLevelsPut(nes, level, before - put);
					put = before;
				}
				level = now;
			}
		}
	}
	b->clock = (uint32_t) (end - (uint64_t) clocks * CPU_HZ);
	if (cycles > put) {
		cartLevelsPut(nes, level, cycles - put);
	}
}

// It never raises the 6502's IRQ
static int bootlegQuiet(struct NES* nes) {
	(void) nes;
	return 0xFFFF;
}

static int32_t bootlegAudioSum(struct NES* nes, uint64_t first, uint64_t last, float sides[2]) {
	(void) nes;
	return cartLevelsSum(first, last, sides);
}

// The IRQ follows bit 6 of the line to come, unless that bit was set on the line the data was last read
static void bootlegLine(struct NES* nes, int line) {
	struct Bootleg* b = STATE(Bootleg);
	nesBoardSync(nes);
	b->line = (uint8_t) line;
	if (!(b->latchedLine & 0x40)) {
		b->irq = (line + 1) & 0x40;
	}
}

static uint8_t bootlegPpuRead(struct NES* nes, uint16_t address) {
	const struct Ppu* ppu = &nes->ppu;
	if (address >= 0x2000) {
		return nes->chrPages[address >> 10][address & 0x3FF];
	}
	bool const drawing = (ppu->showBg || ppu->showSprites) && (ppu->scanline < 240 || ppu->scanline == 261);
	return nes->cart.chr[(drawing ? 0 : 0x2000) | address];
}

static void bootlegSync(struct NES* nes) {
	prg32(nes, 0);
	chr8(nes, 0);
	wram8(nes);
	nesSetMirroring(nes, MIRROR_VERTICAL);
	nes->ppuReadHook = true;
}

static void bootlegReset(struct NES* nes, bool hard) {
	(void) hard;
	on = nes;
	board = STATE(Bootleg);
	memset(board, 0, sizeof(*board));
	z80Power(MOSFET_NMOS);
	for (int i = 0; i < 2; i++) {
		bootlegPsgPower(&board->psg[i]);
		memset(board->volume[i], 15, 4);
	}
	bootlegSync(nes);
}

static bool bootlegLoaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = { STATE_BOOL(struct Bootleg, nmi), STATE_BOOL(struct Bootleg, irq) };
	board = STATE(Bootleg);
	stateBools(board, bools, sizeof(bools) / sizeof(bools[0]));
	z80Loaded();
	bootlegPsgLoaded(&board->psg[0]);
	bootlegPsgLoaded(&board->psg[1]);
	return board->clock < 1789773 && board->spare <= 0 && board->spare > -1000000;
}

const struct Board boardVsBootleg = {
	.name = "VS. System bootleg (Z80 sound)", .blankLines = 24, .reset = bootlegReset, .soundWrite = bootlegSound, .cpuCycles = bootlegCycles,
	.cpuQuiet = bootlegQuiet, .audioSum = bootlegAudioSum, .scanline = bootlegLine, .irqQuietDots = lineQuietDots, .scanlineBlank = true, .ppuRead = bootlegPpuRead, .sync = bootlegSync,
	.loaded = bootlegLoaded, .stateSize = sizeof(struct Bootleg),
};
