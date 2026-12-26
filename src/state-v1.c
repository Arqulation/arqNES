/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

// Save states of arqNES 1.0 to 1.8 (version 1) made into today's. They hold the machine as those builds
// had it in memory; of it, the CPU, the APU and the DMA are laid out otherwise now, and the rest has only
// moved. What comes out goes through the same checks as any other state (state.c), so nothing here has to
// make sense of a damaged one.

_Static_assert(STATE_VERSION == 2, "this makes version 2 states: the newer version's fields are still to be set");
enum { OLD_VERSION = 1 };
enum { HEADER = 16, TAGS = 32 * 4 };
// The machine's size in a version 1 state, and where its cartridge and all that follows began
enum { OLD_NES = 141520, OLD_CART = 3144, OLD_TAIL = OLD_NES - OLD_CART };

#ifndef __i386__

// Fields that hold what they always have: where each was, its bytes, and what it's called now. A field
// that changes its size no longer compiles here: it needs a conversion of its own.
#define MOVED(at, bytes, field) \
	{ at, offsetof(struct NES, field), (bytes) * sizeof(char[sizeof(((struct NES*) 0)->field) == (bytes) ? 1 : -1]) }

static const struct {
	uint32_t from, to, size;
} moved[] = {
	MOVED(0, 2, cpu.pc), MOVED(2, 1, cpu.a), MOVED(3, 1, cpu.x), MOVED(4, 1, cpu.y), MOVED(5, 1, cpu.s),
	MOVED(6, 1, cpu.p), MOVED(7, 1, cpu.opcodeSwap), MOVED(8, 8, cpu.cycles), MOVED(21, 1, cpu.needNmi),
	MOVED(22, 1, cpu.prevNeedNmi), MOVED(23, 1, cpu.runIrq), MOVED(24, 1, cpu.prevRunIrq), MOVED(25, 1, cpu.jammed),
	MOVED(36, 2, cpu.addressBus), MOVED(38, 1, cpu.openBus), MOVED(39, 1, cpu.internalBus),
	MOVED(40, 2920, ppu),
	MOVED(2960, 44, apu.pulse), MOVED(3004, 12, apu.triangle), MOVED(3016, 16, apu.noise),
	MOVED(3032, 1, apu.dmc.irqEnabled), MOVED(3033, 1, apu.dmc.loop), MOVED(3034, 1, apu.dmc.rate),
	MOVED(3038, 1, apu.dmc.output), MOVED(3044, 2, apu.dmc.address), MOVED(3046, 2, apu.dmc.bytesLeft),
	MOVED(3048, 1, apu.dmc.buffer), MOVED(3049, 1, apu.dmc.shifter), MOVED(3051, 1, apu.dmc.silent),
	MOVED(3071, 1, apu.dmc.irqFlag),
	MOVED(3061, 1, apu.frame.fiveStep), MOVED(3061, 1, apu.frame.fiveStepSeen), MOVED(3062, 1, apu.frame.inhibit),
	MOVED(3104, 4, apu.port[0].report), MOVED(3108, 4, apu.port[1].report), MOVED(3099, 1, apu.strobeWritten),
	MOVED(3120, 8, apu.cycles), MOVED(3132, 1, apu.mixDirty),
	// The page a sprite DMA copies, and whether one waits for the CPU's next read
	MOVED(32, 1, dma.spritePage), MOVED(28, 1, dma.spriteAsked),
	{ OLD_CART, offsetof(struct NES, cart), OLD_TAIL },
};

// The rest of the machine as it was, at least by its size and a few fields on the way. If this stops
// compiling, what changed has to be left out of the block above and converted.
#define STILL_AT(at, field) \
	_Static_assert(offsetof(struct NES, field) - offsetof(struct NES, cart) == (at) - OLD_CART, #field " has moved")
_Static_assert(sizeof(struct NES) - offsetof(struct NES, cart) == OLD_TAIL, "the machine after its cartridge has changed");
STILL_AT(8952, cpuClock);
STILL_AT(8984, quietBudget);
STILL_AT(8992, apuPending);
STILL_AT(8996, apuQuiet);
STILL_AT(9004, quietGranted);
STILL_AT(9016, ppuTick);

static uint16_t old16(const uint8_t* p) {
	return (uint16_t) (p[0] | p[1] << 8);
}

// The DMC's timer was kept as the 9-bit shift register the chip counts with: the shifts until it reads 1,
// at which the output unit is clocked
static int dmcTimer(unsigned shift) {
	int n = 0;
	for (shift &= 0x1FF; shift != 1 && n < 511; n++) {
		unsigned const in = shift ? (shift ^ shift >> 4) & 1 : 1;
		shift = shift >> 1 | in << 8;
	}
	return n;
}

// A field of the new machine, which may lie at any address
#define PUT(field, value) do { \
		__typeof__(((struct NES*) 0)->field) const v = (value); \
		memcpy(to + offsetof(struct NES, field), &v, sizeof(v)); \
	} while (0)

static void convertDmc(uint8_t* to, const uint8_t* from) {
	// $4015 bit 4 as last written; whether the reader is on, which follows it 3 or 4 cycles late; and how
	// many of those are left
	bool const asked = from[3053], reading = from[3052];
	uint8_t const late = from[3054];
	bool const active = asked && old16(from + 3046);
	PUT(apu.dmc.active, active);
	PUT(apu.dmc.activeSeen, late > 2 ? reading : active);
	PUT(apu.dmc.reading, late ? reading : active);
	// $4012 and $4013 were kept as the address and the length they stand for
	PUT(apu.dmc.startRegister, old16(from + 3040) >> 6 & 0xFF);
	PUT(apu.dmc.lengthRegister, old16(from + 3042) >> 4 & 0xFF);
	// The buffer had no flag of its own: while a sample played, a byte was in it unless one was on its way
	bool const silent = from[3051], fetching = from[26];
	PUT(apu.dmc.full, !silent && !fetching);
	// The bits left in the shifter, 1 to 8
	PUT(apu.dmc.bitCount, (8 - from[3050]) & 7);
	PUT(apu.dmc.timer, dmcTimer(old16(from + 3036)));
}

// Takes the APU's cycle count, whose lowest bit says which half of its clock comes next
static void convertFrameCounter(uint8_t* to, const uint8_t* from) {
	bool const put = !(from[3120] & 1);
	int32_t clock = old16(from + 3064);
	// APU cycles until a $4017 write restarts the sequence, less one; bit 7 for none
	uint8_t const wait = from[3066];
	int restart = 0;
	if (wait <= 1) {
		clock = -wait;
	} else if (wait <= 4) {
		if (from[3061] && !from[3067]) {
			// The clocks a write of the 5-step mode gives at once came with the write then and come with the
			// restart now: the sequence starts now, two cycles early, rather than give them twice
			clock = put ? -1 : 0;
		} else {
			restart = wait - 1;
		}
	}
	// It counts evenly in gets. From power-on to the first $4017 write it used not to.
	if (!restart && (clock & 1) != put) {
		clock--;
	}
	PUT(apu.frame.clock, clock);
	PUT(apu.frame.restart, restart);
}

static void convertIrq(uint8_t* to, const uint8_t* from) {
	bool const inhibit = from[3062];
	// No $4017 write since power-on; 0 in states before this was kept, which had the inhibit bit set then
	bool const unwritten = from[3134];
	// The frame flag; a $4015 read that is about to clear it; the DMC's flag
	bool const frame = from[3069], cleared = from[3070], dmc = from[3071];
	PUT(apu.frame.written, !unwritten);
	PUT(apu.frame.flag, frame && !inhibit && !cleared);
	PUT(apu.frame.flagSeen, frame);
	// Both raised one IRQ (bit 0 of the lines at 16), and whatever acknowledged one took it away, though the
	// other's flag stayed: a DMC flag without the IRQ keeps its place in $4015 and raises none
	bool const raised = from[3072], shown = from[16] & 1;
	uint8_t source = 0;
	if (frame && !inhibit && !unwritten) {
		source = cleared ? 0 : IRQ_FRAME;
	} else if (dmc && raised) {
		source = IRQ_DMC;
	}
	PUT(cpu.irqLine, (from[16] & ~(IRQ_FRAME | IRQ_DMC)) | (shown ? source : 0));
	PUT(apu.irqDue, shown ? 0 : source);
}

// Length counters and halt bits written in a cycle the APU hasn't run yet (it stands still in overclocked
// time, and a VT369's fast CPU outruns it)
static void convertLengths(uint8_t* to, const uint8_t* from) {
	const uint8_t* const loads = from + 3073;
	const uint8_t* const values = from + 3079;
	const uint8_t* const registers = from + 3083;
	if (loads[0]) {
		PUT(apu.pulse[0].lengthCounter, values[0]);
	}
	if (loads[1]) {
		PUT(apu.pulse[1].lengthCounter, values[1]);
	}
	if (loads[2]) {
		PUT(apu.triangle.lengthCounter, values[2]);
	}
	if (loads[3]) {
		PUT(apu.noise.lengthCounter, values[3]);
	}
	if (from[3078]) {
		PUT(apu.pulse[0].lengthHalt, (registers[0x0] & 0x20) != 0);
		PUT(apu.pulse[1].lengthHalt, (registers[0x4] & 0x20) != 0);
		PUT(apu.triangle.control, (registers[0x8] & 0x80) != 0);
		PUT(apu.noise.lengthHalt, (registers[0xC] & 0x20) != 0);
	}
}

// The machine: to is zeroed
static void convertMachine(uint8_t* to, const uint8_t* from) {
	for (size_t i = 0; i < sizeof(moved) / sizeof(moved[0]); i++) {
		memcpy(to + moved[i].to, from + moved[i].from, moved[i].size);
	}
	PUT(cpu.nmiSampled, from[18] != 0);
	convertDmc(to, from);
	convertFrameCounter(to, from);
	convertIrq(to, from);
	convertLengths(to, from);
	// The strobe, up only once the pads were latched in it, and the shift the last read of each port still owes
	bool const strobe = from[3099];
	PUT(apu.strobe, strobe && from[3100]);
	PUT(apu.port[0].shiftOwed, !strobe && from[3112]);
	PUT(apu.port[1].shiftOwed, !strobe && from[3113]);
	// How long nothing would happen was worked out for the old APU
	PUT(quietBudget, 0);
	PUT(quietGranted, 0);
	PUT(apuQuiet, 0);
}

static uint32_t old32(const uint8_t* p) {
	return p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

static bool isOld(const struct NES* nes, const uint8_t* data) {
	return old32(data) == STATE_MAGIC && old32(data + 4) == OLD_VERSION && old32(data + 8) == OLD_NES &&
		old32(data + 12) == nes->cart.prgCrc;
}

// Some one-chip NES (mapper 256) cartridges had no CHR RAM up to 1.8 and have 8 KB now: a state of one
// comes without it, and gets it blank. to is the machine, converted.
static size_t addedChrRam(const struct NES* nes, uint8_t* to) {
	const struct Cart* const now = &nes->cart;
	struct Cart was;
	memcpy(&was, to + offsetof(struct NES, cart), sizeof(was));
	uint8_t hadRam;
	memcpy(&hadRam, to + offsetof(struct NES, cart.chrRam), 1);
	if (now->mapper != 256 || was.mapper != 256 || was.vramSize || (hadRam && was.chrSize)) {
		return 0;
	}
	if (now->chrRam && !was.chrSize) {
		PUT(cart.chrRam, true);
		PUT(cart.chrSize, now->chrSize);
		return now->chrSize;
	}
	if (!now->chrRam && now->vramSize) {
		PUT(cart.vramSize, now->vramSize);
		return now->vramSize;
	}
	return 0;
}

uint8_t* nesStateUpgrade(const struct NES* nes, const void* data, size_t* size) {
	// A DualSystem's two boards' states come one after the other, each of its full size. Whatever follows
	// the machine in a state is as it was.
	const struct NES* const boards[2] = { nes, nes->dual };
	size_t const count = nes->dual ? 2 : 1;
	size_t const after = nesStateSize(nes) - HEADER - sizeof(struct NES);
	size_t const second = HEADER + OLD_NES + after;
	const uint8_t* from = data;
	if (*size < (count - 1) * second + HEADER + OLD_NES + TAGS || !isOld(nes, from) || (nes->dual && !isOld(nes->dual, from + second))) {
		return NULL;
	}
	size_t left = *size;
	size_t const grown = left - count * OLD_NES + count * sizeof(struct NES);
	size_t const chrRam = nes->cart.chrRam ? nes->cart.chrSize : nes->cart.vramSize;
	uint8_t* const image = calloc(1, grown + chrRam);
	if (!image) {
		return NULL;
	}
	uint8_t* to = image;
	for (size_t i = 0; i < count; i++) {
		uint32_t const header[4] = { STATE_MAGIC, STATE_VERSION, (uint32_t) sizeof(struct NES), boards[i]->cart.prgCrc };
		memcpy(to, header, HEADER);
		convertMachine(to + HEADER, from + HEADER);
		to += HEADER + sizeof(struct NES);
		from += HEADER + OLD_NES;
		left -= HEADER + OLD_NES;
		size_t const added = nes->dual ? 0 : addedChrRam(nes, to - sizeof(struct NES));
		if (added) {
			// It goes after the pages' tags and the work RAM
			size_t const before = TAGS + (nes->cart.wramSize ? nes->cart.wramSize : 0x2000);
			if (left < before) {
				free(image);
				return NULL;
			}
			memcpy(to, from, before);
			to += before + added;
			from += before;
			left -= before;
			*size += added;
		}
		size_t const rest = i + 1 < count ? after : left;
		memcpy(to, from, rest);
		to += rest;
		from += rest;
		left -= rest;
	}
	*size += count * (sizeof(struct NES) - OLD_NES);
	return image;
}

#else

// 32-bit x86 packs the machine closer, and packed it closer then: neither an old state from elsewhere nor
// one of its own has the layout above. They're refused as before.
uint8_t* nesStateUpgrade(const struct NES* nes, const void* data, size_t* size) {
	(void) nes, (void) data, (void) size;
	return NULL;
}

#endif
