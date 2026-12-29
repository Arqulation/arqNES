/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"
#include "par.h"
#include "genie.h"

#include <stdlib.h>
#include <string.h>

// The master clock: NTSC runs the CPU at 1/12 and the PPU at 1/4 of 21.477 MHz, PAL at 1/16 and 1/5
// of 26.6 MHz, and Dendy's CPU at 1/15 of PAL's.

void nesInit(struct NES* nes) {
	memset(nes, 0, sizeof(*nes));
	nes->jumper = -1;
	nes->input.zapperX = nes->input.zapperY = -1;
	nes->frameBuffer = calloc(NES_WIDTH * NES_HEIGHT, sizeof(uint16_t));
	nes->sampleRate = 48000;
}

void nesFree(struct NES* nes) {
	cartFree(nes);
	free(nes->frameBuffer);
	nes->frameBuffer = NULL;
}

void nesSetIrq(struct NES* nes, int source, bool on) {
	if (on) {
		nes->cpu.irqLine |= source;
	} else {
		nes->cpu.irqLine &= ~source;
	}
}

static int bankCount(uint32_t total, uint32_t size) {
	int count = total / size;
	return count ? count : 1;
}

static int wrapBank(int bank, int count) {
	if (bank < 0) {
		bank += count * ((-bank + count - 1) / count);
	}
	return bank % count;
}

void nesMapPrg(struct NES* nes, uint16_t address, uint32_t size, int bank) {
	struct Cart* cart = &nes->cart;
	bank = wrapBank(bank, bankCount(cart->prgSize, size));
	uint32_t offset = bank * size;
	for (uint32_t i = 0; i < size; i += 0x1000) {
		int page = (address + i) >> 12;
		uint32_t at = (offset + i) % cart->prgSize;
		nes->prgPages[page] = cart->prg + at;
		nes->prgWritable[page] = false;
	}
}

void nesMapWram(struct NES* nes, uint16_t address, uint32_t size, int bank, bool writable) {
	struct Cart* cart = &nes->cart;
	uint32_t total = cart->wramSize ? cart->wramSize : 0x2000;
	bank = wrapBank(bank, bankCount(total, size));
	uint32_t offset = bank * size;
	for (uint32_t i = 0; i < size; i += 0x1000) {
		int page = (address + i) >> 12;
		nes->prgPages[page] = cart->wram + (offset + i) % total;
		nes->prgWritable[page] = writable;
	}
}

void nesUnmapPrg(struct NES* nes, uint16_t address, uint32_t size) {
	for (uint32_t i = 0; i < size; i += 0x1000) {
		int page = (address + i) >> 12;
		nes->prgPages[page] = NULL;
		nes->prgWritable[page] = false;
	}
}

void nesMapChr(struct NES* nes, uint16_t address, uint32_t size, int bank) {
	struct Cart* cart = &nes->cart;
	bank = wrapBank(bank, bankCount(cart->chrSize, size));
	uint32_t offset = bank * size;
	for (uint32_t i = 0; i < size; i += 0x400) {
		int page = (address + i) >> 10;
		nes->chrPages[page] = cart->chr + (offset + i) % cart->chrSize;
		nes->chrWritable[page] = cart->chrRam;
	}
}

void nesMapVram(struct NES* nes, uint16_t address, uint32_t size, int bank) {
	struct Cart* cart = &nes->cart;
	if (!cart->vram) {
		nesMapChr(nes, address, size, bank);
		return;
	}
	bank = wrapBank(bank, bankCount(cart->vramSize, size));
	uint32_t offset = bank * size;
	for (uint32_t i = 0; i < size; i += 0x400) {
		int page = (address + i) >> 10;
		nes->chrPages[page] = cart->vram + (offset + i) % cart->vramSize;
		nes->chrWritable[page] = true;
	}
}

void nesSetNametable(struct NES* nes, int index, uint8_t* page) {
	nes->chrPages[8 + index] = page;
	nes->chrPages[12 + index] = page;
	nes->chrWritable[8 + index] = true;
	nes->chrWritable[12 + index] = true;
}

void nesSetMirroring(struct NES* nes, enum Mirroring mirroring) {
	uint8_t* a = nes->ppu.ntRam;
	uint8_t* b = nes->ppu.ntRam + 0x400;
	switch (mirroring) {
	case MIRROR_HORIZONTAL:
		nesSetNametable(nes, 0, a);
		nesSetNametable(nes, 1, a);
		nesSetNametable(nes, 2, b);
		nesSetNametable(nes, 3, b);
		break;
	case MIRROR_VERTICAL:
		nesSetNametable(nes, 0, a);
		nesSetNametable(nes, 1, b);
		nesSetNametable(nes, 2, a);
		nesSetNametable(nes, 3, b);
		break;
	case MIRROR_SCREEN_A:
		for (int i = 0; i < 4; i++) {
			nesSetNametable(nes, i, a);
		}
		break;
	case MIRROR_SCREEN_B:
		for (int i = 0; i < 4; i++) {
			nesSetNametable(nes, i, b);
		}
		break;
	case MIRROR_FOUR:
		nesSetNametable(nes, 0, a);
		nesSetNametable(nes, 1, b);
		nesSetNametable(nes, 2, nes->cart.extraNt);
		nesSetNametable(nes, 3, nes->cart.extraNt + 0x400);
		break;
	}
}

void nesSetRegion(struct NES* nes, enum Region region) {
	nes->region = region;
	switch (region) {
	case REGION_NTSC:
		nes->cpuPeriod = 12;
		nes->ppuPeriod = 4;
		break;
	case REGION_PAL:
		nes->cpuPeriod = 16;
		nes->ppuPeriod = 5;
		break;
	case REGION_DENDY:
		nes->cpuPeriod = 15;
		nes->ppuPeriod = 5;
		break;
	}
}

static void resetMachine(struct NES* nes, bool hard, bool keepBoardSave);

bool nesLoad(struct NES* nes, const uint8_t* data, size_t size) {
	if (!cartLoad(nes, data, size)) {
		return false;
	}
	nes->board = boardFind(&nes->cart);
	if (!nes->board) {
		cartFree(nes);
		return false;
	}
	nesSetRegion(nes, nes->cart.region);
	resetMachine(nes, true, false);
	return true;
}

// Whether this game gets emulators' rules: RAM that starts as all $00, and what a board leaves out for them
bool nesEmulatorRules(const struct NES* nes) {
	return nes->emulatorRules == EMULATOR_RULES_ON || (nes->emulatorRules == EMULATOR_RULES_AUTO && nes->cart.emulatorMade);
}

void nesReset(struct NES* nes, bool hard) {
	resetMachine(nes, hard, true);
}

// A reset; the hard one as the game loads (keepBoardSave false) starts the board's own save blank
static void resetMachine(struct NES* nes, bool hard, bool keepBoardSave) {
	if (!hard && nes->board && nes->board->cpuCycles) {
		nesBoardSync(nes);
	}
	// The game's own pages for its board's reset; the Pro Action Replay's go back over them after
	parUnmap(nes);
	genieUnmap(nes);
	// A board's own battery-backed RAM (the Namco 163's sound RAM, a VT369's EEPROM) keeps its save through the power
	uint8_t battery[512];
	size_t batterySize = 0;
	uint8_t* batteryRam = hard && keepBoardSave && nes->board && nes->board->batteryRam ? nes->board->batteryRam(nes, &batterySize) : NULL;
	bool const keepBattery = batteryRam && batterySize <= sizeof(battery);
	if (keepBattery) {
		memcpy(battery, batteryRam, batterySize);
	}
	if (hard) {
		// Power-on RAM, as the frontend picks it. Real RAM starts unknown. A few games read a byte before
		// writing it: most of those need a $00, and one a byte that isn't, $0011
		int const fill = nesEmulatorRules(nes) ? POWER_RAM_00 : nes->powerRam;
		for (size_t i = 0; i < sizeof(nes->ram); i++) {
			bool const set = fill == POWER_RAM_FF || (fill == POWER_RAM_RUNS && i & 2) || (fill == POWER_RAM_MOSTLY_00 && (i & 0xFF) == 0x11);
			nes->ram[i] = set ? 0xFF : 0x00;
		}
		memset(nes->boardState, 0, sizeof(nes->boardState));
		memset(nes->prgPages, 0, sizeof(nes->prgPages));
		memset(nes->prgWritable, 0, sizeof(nes->prgWritable));
		memset(nes->chrPages, 0, sizeof(nes->chrPages));
		nes->hasJumper = false;
		nes->readHooks = 0;
		nes->watchPpuBus = false;
		nes->ppuReadHook = false;
		nes->masterClock = 0;
		nes->cpu.cycles = 0;
		nes->apu.cycles = 0;
	}
	ppuReset(nes, hard);
	apuReset(nes, hard);
	if (hard) {
		nes->cpuClock = 0;
		// A Dendy powers on at any of five CPU/PPU alignments; this one keeps $2002 reads off the dot edge
		nes->ppuClock = nes->region == REGION_DENDY ? 1 : nes->region == REGION_NTSC ? nes->powerClock : 0;
		nes->ppuCpuClock = 0;
		nes->ppuLag = 0;
		nes->ppuQuietTicks = 0;
		nes->ppuTick = nes->masterClock;
		nes->apuPending = 0;
		nes->apuQuiet = 0;
	}
	if (hard) {
		nesMapChr(nes, 0, 0x2000, 0);
		nesSetMirroring(nes, nes->cart.mirroring);
		if (nes->cart.hasTrainer && nes->cart.wram && nes->cart.wramSize >= 0x2000) {
			memcpy(nes->cart.wram + 0x1000, nes->cart.trainer, 512);
		}
	}
	nes->cpuFast = false;
	nes->cpuThird = 0;
	nesSetRegion(nes, nes->region);
	nes->board->reset(nes, hard);
	if (keepBattery) {
		size_t size = 0;
		uint8_t* ram = nes->board->batteryRam(nes, &size);
		if (ram && size == batterySize) {
			memcpy(ram, battery, size);
		}
	}
	nes->ppuEveryCycle = nes->board->m2Rise != NULL;
	nes->slowCycles = nes->ppuEveryCycle || nes->board->cpuCycle || nes->exactTiming || nes->cpuFast;
	nes->boardPending = 0;
	nes->boardQuiet = nes->board->cpuCycles ? 0 : 0xFFFF;
	nes->mapperQuietTicks = 0;
	nes->quietBudget = nes->quietGranted = 0;
	// A Pro Action Replay's menu, before the reset sequence fetches the vector
	parReset(nes, hard);
	genieReset(nes, hard);
	nes->busShown = false;
	cpuReset(nes, hard);
}

void nesRunFrame(struct NES* nes) {
	if (__builtin_expect(nes->board->frame != NULL, 0) && nes->board->frame(nes)) {
		nesReset(nes, false);
	}
	if (nes->cheatCount) {
		nesCheatFrame(nes);
	}
	nes->frameDone = false;
	nes->audioCount = 0;
	while (!nes->frameDone) {
		cpuStep(nes);
		// The frame ends on the instruction during which VBL starts; while quiet cycles are left the
		// PPU can't have got that far
		if (nes->quietBudget <= 0) {
			cpuSettle(nes);
			if (nes->ppuLag >= nes->ppuQuietTicks) {
				nesPpuSync(nes);
			}
		}
	}
	cpuSettle(nes);
	nesBoardSync(nes);
	nesApuSync(nes);
	apuFlushAudio(nes);
}

// A DualSystem starts with the main board's $4016 bit 1 low and the second's high, so the second
// board's IRQ is raised (bit 1 low raises the other board's, as MAME's vsnes.cpp has it) and it has
// the shared RAM (as Mesen starts it; no other source says)
static void dualStart(struct NES* nes) {
	struct NES* sub = nes->dual;
	nes->inputState.lastWrite &= ~2;
	sub->inputState.lastWrite |= 2;
	nesSetIrq(sub, IRQ_DUAL, true);
	nesSetIrq(nes, IRQ_DUAL, false);
	nes->vsRamAccess = false;
	sub->vsRamAccess = true;
	for (int board = 0; board < 2; board++) {
		struct NES* n = board ? sub : nes;
		nesUnmapPrg(n, 0x6000, 0x2000);
		n->readHooks |= 1 << 6 | 1 << 7;
	}
}

// A VS. DualSystem image holds both boards: the first 32 KB of PRG and the first half of CHR are the
// main board's, the rest the second's. They share 2 KB of RAM. On the protected one (hardware type 6)
// the second board only runs the protection's program, and both take all the CHR.
bool nesLoadDual(struct NES* nes, struct NES* sub, uint8_t* shared, const uint8_t* data, size_t size) {
	if (size < 16 || memcmp(data, "NES\x1A", 4) || (data[7] & 0x0F) != 0x09 || (data[13] >> 4) < 5 || (data[13] >> 4) > 6) {
		return false;
	}
	size_t prg = (data[4] | (data[9] & 0x0F) << 8) * 0x4000, chr = (data[5] | (data[9] & 0xF0) << 4) * 0x2000;
	if (prg <= 0x8000 || size < 16 + prg + chr) {
		return false;
	}
	uint8_t* half = malloc(16 + prg + chr);
	bool ok = half != NULL;
	for (int board = 0; ok && board < 2; board++) {
		bool protection = (data[13] >> 4) == 6;
		size_t p = board ? prg - 0x8000 : 0x8000, c = protection ? chr : chr / 2;
		memcpy(half, data, 16);
		half[4] = (uint8_t) (p / 0x4000);
		half[5] = (uint8_t) (c / 0x2000);
		half[9] = 0;
		memcpy(half + 16, data + 16 + (board ? 0x8000 : 0), p);
		memcpy(half + 16 + p, data + 16 + prg + (board && !protection ? c : 0), c);
		ok = nesLoad(board ? sub : nes, half, 16 + p + c);
	}
	free(half);
	if (!ok) {
		return false;
	}
	memset(shared, 0, 0x800);
	nes->dual = sub;
	sub->dual = nes;
	nes->vsShared = sub->vsShared = shared;
	sub->vsSub = true;
	dualStart(nes);
	return true;
}

void nesResetDual(struct NES* nes, bool hard) {
	nesReset(nes, hard);
	nesReset(nes->dual, hard);
	dualStart(nes);
}

// How far the second board's CPU may trail the main one's at the end of a pass, in CPU cycles. Both
// run from one clock (MAME's vsnes.cpp); keeping them this close, rather than in perfect step, is
// arqNES's own choice.
enum { DUAL_SLACK = 5 };

// One step of a board with its quiet cycles counted, so its cycle count is up to date, and its PPU
// caught up once it has fallen far enough behind
static void dualStep(struct NES* nes) {
	cpuStep(nes);
	cpuSettle(nes);
	if (nes->ppuLag >= nes->ppuQuietTicks) {
		nesPpuSync(nes);
	}
}

// A DualSystem's frame: the main board's, ending at its vertical blank, with the second board's CPU
// brought up to within DUAL_SLACK cycles after every main step. It runs whole steps, so it can end
// up ahead (by a sprite DMA's length) and then waits. Each picture the second board finishes is
// copied to subPicture then, so that always holds a whole one (arqNES's own choice)
void nesRunFrameDual(struct NES* nes, uint16_t* subPicture) {
	struct NES* sub = nes->dual;
	// Cheats are for the main board's game alone
	if (nes->cheatCount) {
		nesCheatFrame(nes);
	}
	// The second board's frameDone is only cleared as its picture is taken
	nes->frameDone = false;
	nes->audioCount = 0;
	sub->audioCount = 0;
	while (!nes->frameDone) {
		dualStep(nes);
		while (nes->cpu.cycles > sub->cpu.cycles + DUAL_SLACK) {
			dualStep(sub);
			if (sub->frameDone) {
				sub->frameDone = false;
				memcpy(subPicture, sub->frameBuffer, NES_WIDTH * NES_HEIGHT * sizeof(*subPicture));
			}
		}
	}
	nesBoardSync(nes);
	nesApuSync(nes);
	apuFlushAudio(nes);
	nesBoardSync(sub);
	nesApuSync(sub);
	apuFlushAudio(sub);
}
