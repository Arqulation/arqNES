/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"

// V.R. Technology's VT02/VT03 "OneBus" (256): an NES on one chip whose program and pattern data share
// one flash. Bank registers at $4100-$410B, pattern banks at $2012-$201A, MMC3-like writes at
// $8000-$FFFF and a line timer IRQ. See docs/notes/vt.md.

struct OneBus {
	uint8_t r41[12];
	// $2010-$201F
	uint8_t r20[16];
	int16_t timer;
	bool running, irqOn;
};

#define OB STATE(OneBus)

// An 8 KB program bank number through $410A and $410B's mixing, and $4100's outer bank
static int prgBank(const struct OneBus* s, uint8_t bank) {
	static const uint8_t low[8] = { 0x3F, 0x1F, 0x0F, 0x07, 0x03, 0x01, 0x00, 0xFF };
	uint8_t m = low[s->r41[0xB] & 7];
	return (s->r41[0] & 0xF0) << 4 | (s->r41[0xA] & (uint8_t) ~m) | (bank & m);
}

// A 1 KB pattern bank for PPU address a ($0000-$1FFF), or -1 for none
static int chrBank(const struct OneBus* s, uint16_t a) {
	int sel = (a >> 10 & 7) ^ (s->r41[5] & 0x80 ? 4 : 0);
	int bank;
	if (sel < 2) {
		bank = (s->r20[6] & 0xFE) | (a >> 10 & 1);
	} else if (sel < 4) {
		bank = (s->r20[7] & 0xFE) | (a >> 10 & 1);
	} else {
		bank = s->r20[2 + (sel - 4)];
	}
	static const uint8_t high[8] = { 0x00, 0x80, 0xC0, 0, 0xE0, 0xF0, 0xF8, 0 };
	uint8_t mix = s->r20[0xA] & 7;
	if (mix == 3 || mix == 7) {
		return -1;
	}
	bank = (bank & ~high[mix]) | (s->r20[0xA] & high[mix]);
	return (s->r41[0] & 0x0F) << 11 | (s->r20[8] >> 4 & 7) << 8 | bank;
}

static void onebusSync(struct NES* nes) {
	struct OneBus* s = OB;
	bool two = s->r41[0xB] & 0x40, swap = s->r41[5] & 0x40;
	prg8(nes, 0x8000, prgBank(s, two || !swap ? (swap ? s->r41[9] : s->r41[7]) : 0xFE));
	prg8(nes, 0xA000, prgBank(s, s->r41[8]));
	prg8(nes, 0xC000, prgBank(s, two || swap ? (swap ? s->r41[7] : s->r41[9]) : 0xFE));
	prg8(nes, 0xE000, prgBank(s, 0xFF));
	for (int i = 0; i < 8; i++) {
		int bank = chrBank(s, (uint16_t) (i << 10));
		chr1(nes, (uint16_t) (i << 10), bank < 0 ? 0 : bank);
	}
	if (s->r41[6] & 2) {
		int p = s->r41[6] & 1;
		mirrorPages(nes, p, p, p, p);
	} else if (s->r41[6] & 1) {
		mirrorPages(nes, 0, 0, 1, 1);
	} else {
		mirrorPages(nes, 0, 1, 0, 1);
	}
}

static void timerWrite(struct NES* nes, int reg, uint8_t value) {
	struct OneBus* s = OB;
	s->r41[reg] = value;
	switch (reg) {
	case 1:
		s->running = false;
		break;
	case 2:
		s->timer = s->r41[1];
		s->running = true;
		break;
	case 3:
		s->irqOn = false;
		nesSetIrq(nes, IRQ_MAPPER, false);
		break;
	case 4:
		s->irqOn = true;
		break;
	}
}

static void onebusWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	if (address >= 0x4100 && address <= 0x410B) {
		int reg = address & 0xF;
		if (reg >= 1 && reg <= 4) {
			timerWrite(nes, reg, value);
		} else {
			s->r41[reg] = value;
			onebusSync(nes);
		}
		return;
	}
	if (address < 0x8000 || (s->r41[0xB] & 8)) {
		return;
	}
	// MMC3's registers, onto the SoC's
	static const uint8_t targets[6] = { 6, 7, 2, 3, 4, 5 };
	bool odd = address & 1;
	switch (address & 0xE000) {
	case 0x8000:
		if (!odd) {
			s->r41[5] = value & ~0x20;
		} else if ((s->r41[5] & 7) < 6) {
			s->r20[targets[s->r41[5] & 7]] = value;
		} else {
			s->r41[(s->r41[5] & 7) == 6 ? 7 : 8] = value;
		}
		break;
	case 0xA000:
		if (!odd) {
			s->r41[6] = (s->r41[6] & 0xFE) | (value & 1);
		}
		break;
	case 0xC000:
		timerWrite(nes, odd ? 2 : 1, value);
		return;
	case 0xE000:
		timerWrite(nes, odd ? 4 : 3, value);
		return;
	}
	onebusSync(nes);
}

// $2010-$201F, which the PPU doesn't see
static void onebusRegisterWrite(struct NES* nes, uint16_t address, uint8_t value) {
	if (address & 0x10) {
		OB->r20[address & 0xF] = value;
		onebusSync(nes);
	}
}

static uint8_t onebusRegisterRead(struct NES* nes, uint16_t address) {
	return OB->r20[address & 0xF];
}

static void onebusScanline(struct NES* nes, int line) {
	struct OneBus* s = OB;
	if (s->running && line < 0xE0 && --s->timer < 0 && s->irqOn) {
		nesSetIrq(nes, IRQ_MAPPER, true);
	}
}

static void onebusReset(struct NES* nes, bool hard) {
	(void) hard;
	struct OneBus* s = OB;
	memset(s, 0, sizeof(*s));
	s->r41[8] = 1;
	s->r41[9] = 2;
	nesSetIrq(nes, IRQ_MAPPER, false);
	wram8(nes);
	onebusSync(nes);
}

static bool onebusLoaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = { STATE_BOOL(struct OneBus, running), STATE_BOOL(struct OneBus, irqOn) };
	stateBools(OB, bools, sizeof(bools) / sizeof(bools[0]));
	return true;
}

const struct Board boardOneBus = {
	.name = "OneBus", .reset = onebusReset, .write = onebusWrite, .sync = onebusSync, .loaded = onebusLoaded,
	.registerWrite = onebusRegisterWrite, .registerRead = onebusRegisterRead, .ownsRegisters2010 = true,
	.scanline = onebusScanline, .stateSize = sizeof(struct OneBus),
};
