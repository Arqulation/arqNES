/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"

// Broke Studio's Rainbow (682), from its mapper document (version 1): an FPGA with registers at
// $4100-$41FF, banking PRG ROM, PRG RAM and 8 KB of its own FPGA RAM in windows of 4 to 32 KB, CHR from
// ROM, RAM, FPGA RAM or CIRAM in windows of 1 to 8 KB, each name table from any of those with a fill
// mode and per-tile attributes or 4 KB pattern banks, an MMC5-like scanline IRQ, a CPU-cycle IRQ,
// VRC6-like sound and a Wi-Fi chip. The Wi-Fi chip isn't there: it reads as idle, with nothing
// received. The window split, the sprite banks and the OAM routines aren't modelled.
//
// The FPGA RAM is the work RAM's last 8 KB (cart.c adds it), so the PPU's pointers into it survive a
// save state.

struct Rainbow {
	uint8_t r[0x100];
	// The scanline IRQ: whether it's enabled and pending, the frame's line, the dots left before it
	// fires (in fifths of a dot), and the cycles it's been pending (the jitter counter)
	bool lineEnabled, linePending, inFrame;
	uint8_t line, jitter;
	int32_t lineCountdown;
	// The CPU-cycle IRQ
	uint16_t cycleCounter;
	bool cycleEnabled, cyclePending, cycleParity;
	// FPGA RAM's auto-increment port
	uint16_t autoAddress;
	// The last name table fetch: its name table and the byte's offset, for the attribute and pattern
	// fetches after it
	uint8_t lastNametable;
	uint16_t lastTile;
	struct Vrc6Sound sound;
};

#define RB STATE(Rainbow)
#define REG(a) (RB->r[(a) & 0xFF])

static uint8_t* fpgaRam(struct NES* nes) {
	return nes->cart.wram + nes->cart.wramSize - 0x2000;
}

static uint32_t prgRamSize(const struct NES* nes) {
	return nes->cart.wramSize - 0x2000;
}

// A CPU window of size bytes from PRG RAM (bank in that size), unmapped without PRG RAM
static void mapPrgRam(struct NES* nes, uint16_t address, uint32_t size, int bank) {
	uint32_t const total = prgRamSize(nes);
	for (uint32_t i = 0; i < size; i += 0x1000) {
		int const page = (address + i) >> 12;
		nes->prgPages[page] = total ? nes->cart.wram + ((uint32_t) bank * size + i) % total : NULL;
		nes->prgWritable[page] = total != 0;
	}
}

static void mapFpga(struct NES* nes, uint16_t address, uint32_t size, uint32_t offset) {
	for (uint32_t i = 0; i < size; i += 0x1000) {
		int const page = (address + i) >> 12;
		nes->prgPages[page] = fpgaRam(nes) + ((offset + i) & 0x1FFF);
		nes->prgWritable[page] = true;
	}
}

// A PRG ROM window ($8000-$FFFF): its upper register's bit 7 picks PRG RAM, bits 0-2 and the lower
// register the bank, in the window's size
static void mapRomWindow(struct NES* nes, uint16_t address, uint32_t size) {
	int const slot = (address >> 12) & 7;
	uint8_t const upper = REG(0x08 + slot), lower = REG(0x18 + slot);
	int const bank = (upper & 7) << 8 | lower;
	if (upper & 0x80) {
		mapPrgRam(nes, address, size, bank);
	} else {
		nesMapPrg(nes, address, size, bank);
	}
}

// $6000-$7FFF in one 8 KB window or two 4 KB: PRG ROM, PRG RAM or FPGA RAM by bits 6-7
static void mapRamWindow(struct NES* nes, uint16_t address, uint32_t size, int which) {
	uint8_t const upper = REG(0x06 + which), lower = REG(0x16 + which);
	int const bank = (upper & 7) << 8 | lower;
	switch (upper >> 6) {
	case 2:
		mapPrgRam(nes, address, size, bank);
		break;
	case 3:
		mapFpga(nes, address, size, size == 0x2000 ? 0 : (uint32_t) (bank & 1) * 0x1000);
		break;
	default:
		nesMapPrg(nes, address, size, bank);
		break;
	}
}

static void rainbowSyncPrg(struct NES* nes) {
	switch (REG(0x00) & 7) {
	case 0:
		mapRomWindow(nes, 0x8000, 0x8000);
		break;
	case 1:
		mapRomWindow(nes, 0x8000, 0x4000);
		mapRomWindow(nes, 0xC000, 0x4000);
		break;
	case 2:
		mapRomWindow(nes, 0x8000, 0x4000);
		mapRomWindow(nes, 0xC000, 0x2000);
		mapRomWindow(nes, 0xE000, 0x2000);
		break;
	case 3:
		for (uint16_t a = 0x8000; a; a = (uint16_t) (a + 0x2000)) {
			mapRomWindow(nes, a, 0x2000);
		}
		break;
	default:
		for (uint32_t a = 0x8000; a < 0x10000; a += 0x1000) {
			mapRomWindow(nes, (uint16_t) a, 0x1000);
		}
		break;
	}
	if (REG(0x00) & 0x80) {
		mapRamWindow(nes, 0x6000, 0x1000, 0);
		mapRamWindow(nes, 0x7000, 0x1000, 1);
	} else {
		mapRamWindow(nes, 0x6000, 0x2000, 0);
	}
	mapFpga(nes, 0x5000, 0x1000, (uint32_t) (REG(0x15) & 1) * 0x1000);
}

// CHR RAM: the cart's own beside ROM, or its only CHR
static uint8_t* chrRam(struct NES* nes, uint32_t* size) {
	if (nes->cart.vram) {
		*size = nes->cart.vramSize;
		return nes->cart.vram;
	}
	*size = nes->cart.chrSize;
	return nes->cart.chr;
}

// The pattern source picked by $4120 bits 6-7 (0 ROM, 1 RAM), its size and whether it's writable
static uint8_t* chrSource(struct NES* nes, int source, uint32_t* size, bool* writable) {
	if (source == 1) {
		*writable = true;
		return chrRam(nes, size);
	}
	*size = nes->cart.chrSize;
	*writable = nes->cart.chrRam;
	return nes->cart.chr;
}

static void rainbowSyncChr(struct NES* nes) {
	uint8_t const control = REG(0x20);
	int const source = control >> 6;
	if (source >= 2) {
		for (int page = 0; page < 8; page++) {
			nes->chrPages[page] = source == 2 ? fpgaRam(nes) + (page & 3) * 0x400 : nes->ppu.ntRam + (page & 1) * 0x400;
			nes->chrWritable[page] = true;
		}
		return;
	}
	uint32_t size;
	bool writable;
	uint8_t* base = chrSource(nes, source, &size, &writable);
	int const mode = control & 7;
	// Window size: 8 KB down to 1 KB (512-byte windows are taken a 1 KB page at a time, from the even one)
	uint32_t const window = mode >= 3 ? 0x400 : 0x2000u >> mode;
	for (int page = 0; page < 8; page++) {
		uint32_t const address = (uint32_t) page * 0x400;
		int const slot = mode >= 4 ? page * 2 : (int) (address / window);
		int const bank = (REG(0x30 + slot) & 0x3F) << 8 | REG(0x40 + slot);
		uint32_t const unit = mode >= 4 ? 0x200 : window;
		uint32_t const offset = (uint32_t) bank * unit + (mode >= 4 ? 0 : address % window);
		nes->chrPages[page] = size ? base + offset % size : nes->ppu.ntRam;
		nes->chrWritable[page] = writable;
	}
}

static void rainbowSyncNametables(struct NES* nes) {
	uint32_t ramSize;
	uint8_t* ram = chrRam(nes, &ramSize);
	for (int i = 0; i < 4; i++) {
		uint8_t const control = REG(0x2A + i), bank = REG(0x26 + i);
		uint8_t* page;
		bool writable = true;
		switch (control >> 6) {
		case 0:
			page = nes->ppu.ntRam + (bank & 1) * 0x400;
			break;
		case 1:
			page = ramSize ? ram + (uint32_t) bank * 0x400 % ramSize : nes->ppu.ntRam;
			break;
		case 2:
			page = fpgaRam(nes) + (bank & 3) * 0x400;
			break;
		default:
			page = nes->cart.chrSize ? nes->cart.chr + (uint32_t) bank * 0x400 % nes->cart.chrSize : nes->ppu.ntRam;
			writable = nes->cart.chrRam;
			break;
		}
		nesSetNametable(nes, i, page);
		nes->chrWritable[8 + i] = nes->chrWritable[12 + i] = writable;
	}
	// Fetches are watched only while a name table fills, or brings its own attributes or patterns
	bool watch = false;
	for (int i = 0; i < 4; i++) {
		watch |= (REG(0x2A + i) & 0x23) != 0;
	}
	nes->ppuReadHook = watch;
}

static void rainbowSyncVectors(struct NES* nes) {
	if (REG(0x6B) & 3) {
		nes->readHooks |= 1 << 15;
	} else {
		nes->readHooks &= ~(1 << 15);
	}
}

static void rainbowSync(struct NES* nes) {
	rainbowSyncPrg(nes);
	rainbowSyncChr(nes);
	rainbowSyncNametables(nes);
	rainbowSyncVectors(nes);
}

static void rainbowIrq(struct NES* nes) {
	struct Rainbow* s = RB;
	bool const line = s->lineEnabled && s->linePending;
	bool const cycle = s->cycleEnabled && s->cyclePending;
	nesSetIrq(nes, IRQ_MAPPER, line || cycle);
}

static uint8_t ipcm(struct NES* nes) {
	int levels[3];
	vrc6SoundLevels(&RB->sound, levels);
	int const sum = levels[0] / 380 + levels[1] / 380 + levels[2] / 380;
	return (uint8_t) ((sum > 63 ? 63 : sum) << 1);
}

static uint8_t rainbowRead(struct NES* nes, uint16_t address) {
	struct Rainbow* s = RB;
	if (address >= 0xF000) {
		uint8_t const* page = nes->prgPages[15];
		uint8_t const value = page ? page[address & 0xFFF] : nes->cpu.openBus;
		if ((REG(0x6B) & 1) && (address == 0xFFFA || address == 0xFFFB)) {
			return address & 1 ? REG(0x6C) : REG(0x6D);
		}
		if ((REG(0x6B) & 2) && (address == 0xFFFE || address == 0xFFFF)) {
			return address & 1 ? REG(0x6E) : REG(0x6F);
		}
		return value;
	}
	if (address >= 0x4800) {
		return fpgaRam(nes)[0x1800 | (address & 0x7FF)];
	}
	switch (address) {
	case 0x4011:
		if (REG(0x5A) & 4) {
			s->cyclePending = false;
			s->cycleEnabled = REG(0x5A) & 2;
			rainbowIrq(nes);
		}
		return (REG(0xA9) & 4) ? ipcm(nes) : nes->cpu.openBus;
	case 0x4150:
		return s->inFrame ? s->line : 0xFF;
	case 0x4151: {
		// The HBlank and In-Frame flags; the read acknowledges the IRQ, as the register's own text has it
		// (games' handlers do just this)
		uint8_t const value = (uint8_t) ((s->inFrame && s->lineCountdown <= 0 && s->linePending ? 0x80 : 0) | (s->inFrame ? 0x40 : 0));
		s->linePending = false;
		rainbowIrq(nes);
		return value;
	}
	case 0x4154:
		return s->jitter;
	case 0x4157:
		return s->cycleParity ? 0x80 : 0;
	case 0x415F: {
		uint8_t const value = fpgaRam(nes)[s->autoAddress & 0x1FFF];
		s->autoAddress = (uint16_t) ((s->autoAddress + REG(0x5E)) & 0x1FFF);
		return value;
	}
	case 0x4160:
		// Version 1, on an emulator
		return 1 << 5 | 1;
	case 0x4161:
		return (uint8_t) ((s->lineEnabled && s->linePending ? 0x80 : 0) | (s->cycleEnabled && s->cyclePending ? 0x40 : 0));
	case 0x4190:
		return REG(0x90) & 3;
	case 0x4191:
		// Nothing received, nothing waiting
		return 0;
	case 0x4192:
		// Every message counts as sent
		return 0x80;
	case 0x4280:
	case 0x4282:
		// The OAM routines aren't modelled: return at once
		return 0x60;
	}
	return nes->cpu.openBus;
}

static void rainbowWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct Rainbow* s = RB;
	if (address >= 0x4800 && address < 0x5000) {
		fpgaRam(nes)[0x1800 | (address & 0x7FF)] = value;
		return;
	}
	if (address < 0x4100 || address >= 0x4200) {
		return;
	}
	REG(address) = value;
	switch (address) {
	case 0x4151:
		s->lineEnabled = true;
		break;
	case 0x4152:
		s->lineEnabled = s->linePending = false;
		break;
	case 0x4153:
		REG(address) = value < 1 ? 1 : value > 170 ? 170 : value;
		break;
	case 0x4157:
		s->cycleParity = false;
		break;
	case 0x415A:
		s->cyclePending = false;
		s->cycleEnabled = value & 1;
		if (s->cycleEnabled) {
			s->cycleCounter = (uint16_t) (REG(0x58) << 8 | REG(0x59));
		}
		break;
	case 0x415B:
		s->cyclePending = false;
		s->cycleEnabled = REG(0x5A) & 2;
		break;
	case 0x415C:
	case 0x415D:
		s->autoAddress = (uint16_t) ((REG(0x5C) & 0x1F) << 8 | REG(0x5D));
		break;
	case 0x415F:
		fpgaRam(nes)[s->autoAddress & 0x1FFF] = value;
		s->autoAddress = (uint16_t) ((s->autoAddress + REG(0x5E)) & 0x1FFF);
		break;
	default:
		if (address >= 0x41A0 && address <= 0x41A8) {
			int const n = address - 0x41A0;
			vrc6SoundWrite(&s->sound, n / 3, n % 3, value);
		} else if (address < 0x4150 || (address >= 0x416B && address <= 0x416F)) {
			rainbowSync(nes);
		}
		return;
	}
	rainbowIrq(nes);
}

static void rainbowCycle(struct NES* nes) {
	struct Rainbow* s = RB;
	s->cycleParity = !s->cycleParity;
	if (s->cycleEnabled && s->cycleCounter && !--s->cycleCounter) {
		s->cyclePending = true;
		s->cycleCounter = (uint16_t) (REG(0x58) << 8 | REG(0x59));
		rainbowIrq(nes);
	}
	if (s->lineCountdown > 0) {
		s->lineCountdown -= nes->region == REGION_NTSC ? 15 : 16;
		if (s->lineCountdown <= 0) {
			s->linePending = true;
			s->jitter = 0;
			rainbowIrq(nes);
		}
	} else if (s->linePending) {
		s->jitter++;
	}
	vrc6SoundCycle(&s->sound);
}

// Each line's start while rendering: the line counted, and the IRQ set going offset two-dot steps in
// on its target line
static void rainbowScanline(struct NES* nes, int line) {
	struct Rainbow* s = RB;
	if (line >= 240) {
		s->inFrame = s->linePending = false;
		s->lineCountdown = 0;
		s->line = 0;
		rainbowIrq(nes);
		return;
	}
	s->inFrame = true;
	s->line = (uint8_t) line;
	if (REG(0x50) == line) {
		s->lineCountdown = REG(0x53) * 2 * 5;
	}
}

static int rainbowAudio(struct NES* nes) {
	if (!(REG(0xA9) & 3)) {
		return 0;
	}
	return vrc6SoundOutput(&RB->sound) * (REG(0xAA) & 15) / 15;
}

// Fetches while rendering: a filling name table's tile and palette, and a name table's own attributes
// and 4 KB pattern banks from its 1 KB of FPGA RAM
static uint8_t rainbowPpuRead(struct NES* nes, uint16_t address) {
	struct Rainbow* s = RB;
	uint8_t* page = nes->chrPages[(address >> 10) & 15];
	uint8_t const value = page ? page[address & 0x3FF] : 0;
	const struct Ppu* ppu = &nes->ppu;
	bool const rendering = (ppu->showBg || ppu->showSprites) && (ppu->scanline < 240 || ppu->scanline >= 261);
	if (!rendering || ppu->spriteFetch) {
		return value;
	}
	if (address >= 0x2000) {
		int const table = (address >> 10) & 3;
		uint8_t const control = REG(0x2A + table);
		if ((address & 0x3FF) < 0x3C0) {
			s->lastNametable = (uint8_t) table;
			s->lastTile = address & 0x3FF;
			return (control & 0x20) ? REG(0x24) : value;
		}
		if (control & 0x20) {
			return (uint8_t) ((REG(0x25) & 3) * 0x55);
		}
		if (control & 1) {
			uint8_t const ext = fpgaRam(nes)[((control >> 2) & 3) * 0x400 + s->lastTile];
			return (uint8_t) ((ext >> 6) * 0x55);
		}
		return value;
	}
	uint8_t const control = REG(0x2A + s->lastNametable);
	if (control & 2) {
		uint8_t const ext = fpgaRam(nes)[((control >> 2) & 3) * 0x400 + s->lastTile];
		uint32_t size;
		bool writable;
		uint8_t const* base = chrSource(nes, REG(0x20) >> 6 & 1, &size, &writable);
		uint32_t const bank = (uint32_t) (REG(0x21) & 0x1F) << 6 | (ext & 0x3F);
		return size ? base[(bank * 0x1000 + (address & 0xFFF)) % size] : value;
	}
	return value;
}

static void rainbowReset(struct NES* nes, bool hard) {
	struct Rainbow* s = RB;
	if (hard) {
		memset(s, 0, sizeof(*s));
		memset(fpgaRam(nes), 0, 0x2000);
	}
	static const struct { uint8_t reg, value; } resets[] = {
		{ 0x00, 0x00 }, { 0x08, 0x00 }, { 0x18, 0x00 }, { 0x20, 0x00 }, { 0x30, 0x00 }, { 0x40, 0x00 }, { 0x26, 0x00 },
		{ 0x27, 0x00 }, { 0x28, 0x01 }, { 0x29, 0x01 }, { 0x2E, 0x00 }, { 0x2A, 0x00 }, { 0x2B, 0x00 }, { 0x2C, 0x00 },
		{ 0x2D, 0x00 }, { 0x2F, 0x80 }, { 0x52, 0x00 }, { 0x53, 0x87 }, { 0x5A, 0x00 }, { 0x6B, 0x00 }, { 0x90, 0x00 },
		{ 0xA9, 0x00 }, { 0xAA, 0x0F },
	};
	for (size_t i = 0; i < sizeof(resets) / sizeof(resets[0]); i++) {
		s->r[resets[i].reg] = resets[i].value;
	}
	// The window at $C000-$FFFF (or $E000-$FFFF) starts at the last bank, where the reset vector is
	for (int i = 0; i < 8; i++) {
		s->r[0x08 + i] = 0x07;
		s->r[0x18 + i] = 0xFF;
	}
	s->r[0x08] = 0x00;
	s->r[0x18] = 0x00;
	s->lineEnabled = s->linePending = s->cycleEnabled = s->cyclePending = false;
	s->lineCountdown = 0;
	nes->readHooks |= 1 << 4;
	nesSetIrq(nes, IRQ_MAPPER, false);
	rainbowSync(nes);
}

static bool rainbowLoaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = { STATE_BOOL(struct Rainbow, lineEnabled), STATE_BOOL(struct Rainbow, linePending),
		STATE_BOOL(struct Rainbow, inFrame), STATE_BOOL(struct Rainbow, cycleEnabled), STATE_BOOL(struct Rainbow, cyclePending),
		STATE_BOOL(struct Rainbow, cycleParity) };
	stateBools(RB, bools, sizeof(bools) / sizeof(bools[0]));
	vrc6SoundLoaded(&RB->sound);
	RB->lastNametable &= 3;
	RB->lastTile &= 0x3FF;
	return true;
}

const struct Board boardRainbow = {
	.name = "Rainbow", .reset = rainbowReset, .write = rainbowWrite, .read = rainbowRead, .ppuRead = rainbowPpuRead,
	.cpuCycle = rainbowCycle, .scanline = rainbowScanline, .irqQuietDots = lineQuietDots, .audio = rainbowAudio, .sync = rainbowSync, .loaded = rainbowLoaded,
	.stateSize = sizeof(struct Rainbow),
};
