/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"

// Mapper chips: MMC2/MMC4, Sunsoft FME-7, Konami VRC2/VRC4, Taito TC0190, Jaleco SS88006 and Namco
// 163/175/340, after the NESdev wiki's descriptions.

// MMC2 (9) and MMC4 (10): two CHR banks per half, switched by fetching tile $FD or $FE
struct Mmc2 {
	uint8_t prg, chr[4], latch[2], mirroring;
};

static void mmc2Sync(struct NES* nes) {
	struct Mmc2* m = STATE(Mmc2);
	if (nes->cart.mapper == 9) {
		prg8(nes, 0x8000, m->prg & 15);
		prg8(nes, 0xA000, -3);
		prg8(nes, 0xC000, -2);
		prg8(nes, 0xE000, -1);
	} else {
		prg16(nes, 0x8000, m->prg & 15);
		prg16(nes, 0xC000, -1);
	}
	chr4(nes, 0x0000, m->chr[m->latch[0]]);
	chr4(nes, 0x1000, m->chr[2 + m->latch[1]]);
	nesSetMirroring(nes, (m->mirroring & 1) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
}

static void mmc2Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Mmc2* m = STATE(Mmc2);
	switch (address & 0xF000) {
	case 0xA000:
		m->prg = value;
		break;
	case 0xB000:
	case 0xC000:
	case 0xD000:
	case 0xE000:
		m->chr[((address >> 12) - 0xB)] = value & 0x1F;
		break;
	case 0xF000:
		m->mirroring = value;
		break;
	default:
		return;
	}
	mmc2Sync(nes);
}

static uint8_t mmc2PpuRead(struct NES* nes, uint16_t address) {
	struct Mmc2* m = STATE(Mmc2);
	uint8_t* page = nes->chrPages[(address >> 10) & 15];
	uint8_t value = page ? page[address & 0x3FF] : 0;
	// The bank switches after the fetch that triggers it
	uint16_t tile = address & 0x0FF8;
	int half = (address >> 12) & 1;
	if (address < 0x2000 && (tile == 0x0FD8 || tile == 0x0FE8)) {
		// MMC2's first half switches on one address only
		if (half || nes->cart.mapper == 10 || (address & 7) == 0) {
			uint8_t latch = tile == 0x0FE8;
			if (m->latch[half] != latch) {
				m->latch[half] = latch;
				chr4(nes, half ? 0x1000 : 0x0000, m->chr[half * 2 + latch]);
			}
		}
	}
	return value;
}

static void mmc2Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Mmc2));
	}
	nes->ppuReadHook = true;
	wram8(nes);
	mmc2Sync(nes);
}

// A state's latches: each picks one of its half's two banks
static bool mmc2Loaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	struct Mmc2* m = STATE(Mmc2);
	m->latch[0] &= 1;
	m->latch[1] &= 1;
	return true;
}

const struct Board boardMmc2 = {
	.name = "MMC2/MMC4", .reset = mmc2Reset, .write = mmc2Write, .ppuRead = mmc2PpuRead, .sync = mmc2Sync,
	.loaded = mmc2Loaded, .stateSize = sizeof(struct Mmc2),
};

// Sunsoft FME-7 (69)
// Sunsoft 5B's sound (FME-7's sound version): an AY-3-8910's three square channels, noise and
// envelope, clocked at half the CPU's rate and counted in 16s: a tone flips every period, noise
// shifts every two, and the envelope's 32 steps (a YM2149's) take one each
struct Fme7 {
	uint8_t command, regs[16];
	uint16_t counter;
	bool irqEnabled, counting;
	struct Sunsoft5b audio;
};

// The 5B's logarithmic DAC, NESdev's Sunsoft 5B audio: a 5-bit level, 1.5 dB a step, 0 and 1 silent.
// The volume register gives the odd levels (volume v is level 2v + 1); the envelope all 32. A channel
// at full volume is about 8 dB louder than one 2A03 square at volume 15, by rainwarrior's recordings
// of a real 5B (NESdev forum, "VRC7 and 5B amplifier investigation"); Nestopia mixes it at 7.9 dB
// (16383 * 94 / 85 against its 7315 for the square, on the same curve as ours), used here. Above
// about volume 14 on one channel the 5B's amplifier compresses; that isn't modelled.
static const uint16_t dacLevel[32] = { 0, 0, 99, 117, 139, 165, 197, 234, 278, 330, 392, 466, 554, 659, 783, 930, 1106, 1314, 1562, 1856, 2206, 2622, 3116, 3703, 4401, 5231, 6217, 7389, 8782, 10437, 12405, 14743 };

void sunsoft5bWrite(struct Sunsoft5b* a, uint8_t value) {
	// A register select with its high nibble set disables writes, as on the YM2149F
	if (a->address & 0xF0) {
		return;
	}
	a->regs[a->address & 15] = value;
	if ((a->address & 15) == 13) {
		a->envelopeStep = 0;
		a->envelopeHolding = false;
		a->envelopeFlip = false;
		a->envelopeTimer = 0;
	}
}

void sunsoft5bCycle(struct Sunsoft5b* a) {
	if (++a->divider < 16) {
		return;
	}
	a->divider = 0;
	for (int i = 0; i < 3; i++) {
		uint16_t period = a->regs[i * 2] | ((a->regs[i * 2 + 1] & 15) << 8);
		if (++a->toneTimer[i] >= (period ? period : 1)) {
			a->toneTimer[i] = 0;
			a->toneOut[i] = !a->toneOut[i];
		}
	}
	uint8_t noisePeriod = a->regs[6] & 0x1F;
	if (++a->noiseTimer >= (noisePeriod ? noisePeriod : 1) * 2) {
		a->noiseTimer = 0;
		uint32_t bit = (a->noiseShift ^ (a->noiseShift >> 3)) & 1;
		a->noiseShift = (a->noiseShift >> 1) | (bit << 16);
	}
	uint32_t envelopePeriod = a->regs[11] | (a->regs[12] << 8);
	if (!a->envelopeHolding && ++a->envelopeTimer >= (envelopePeriod ? envelopePeriod : 1)) {
		a->envelopeTimer = 0;
		if (++a->envelopeStep >= 32) {
			// A ramp ends: hold (shapes $00-$07 and those with hold set), or start the next ramp, the
			// other way for the alternating shapes
			uint8_t shape = a->regs[13];
			if (!(shape & 8) || (shape & 1)) {
				a->envelopeHolding = true;
				a->envelopeStep = 31;
			} else {
				a->envelopeStep = 0;
				a->envelopeFlip ^= (shape & 2) != 0;
			}
		}
	}
}

// Each of the three squares' level (noise mixed in as the chip does); the chip's output is their sum
void sunsoft5bLevels(const struct Sunsoft5b* a, int out[3]) {
	// The envelope's 5-bit level, straight to the DAC: ramping up (attack) or down, flipped on
	// alternate ramps; held at 0 after one ramp for $00-$07, else at the far end of the ramp, or the
	// near end with alternate ($0B and $0F turn as they stop)
	uint8_t shape = a->regs[13];
	bool attack = shape & 4;
	int level;
	if (a->envelopeHolding) {
		level = (shape & 8) && (attack ^ ((shape & 2) != 0)) ? 31 : 0;
	} else {
		level = (attack ^ a->envelopeFlip) ? a->envelopeStep : 31 - a->envelopeStep;
	}
	for (int i = 0; i < 3; i++) {
		bool toneOff = a->regs[7] & (1 << i), noiseOff = a->regs[7] & (8 << i);
		bool on = (toneOff || a->toneOut[i]) && (noiseOff || (a->noiseShift & 1));
		uint8_t volume = a->regs[8 + i];
		out[i] = on ? dacLevel[(volume & 0x10) ? level : (volume & 15) * 2 + 1] : 0;
	}
}

void sunsoft5bLoaded(struct Sunsoft5b* a) {
	static const struct StateBool bools[] = {
		STATE_BOOL(struct Sunsoft5b, toneOut), STATE_BOOL(struct Sunsoft5b, envelopeHolding),
		STATE_BOOL(struct Sunsoft5b, envelopeFlip),
	};
	stateBools(a, bools, sizeof(bools) / sizeof(bools[0]));
	a->envelopeStep &= 31;
}

int sunsoft5bOutput(const struct Sunsoft5b* a) {
	int levels[3];
	sunsoft5bLevels(a, levels);
	return levels[0] + levels[1] + levels[2];
}

static void fme7Sync(struct NES* nes) {
	struct Fme7* f = STATE(Fme7);
	for (int i = 0; i < 8; i++) {
		chr1(nes, i * 0x400, f->regs[i]);
	}
	uint8_t r8 = f->regs[8];
	if (r8 & 0x40) {
		if (r8 & 0x80) {
			nesMapWram(nes, 0x6000, 0x2000, r8 & 0x3F, true);
		} else {
			nesUnmapPrg(nes, 0x6000, 0x2000);
		}
	} else {
		prg8(nes, 0x6000, r8 & 0x3F);
	}
	prg8(nes, 0x8000, f->regs[9] & 0x3F);
	prg8(nes, 0xA000, f->regs[10] & 0x3F);
	prg8(nes, 0xC000, f->regs[11] & 0x3F);
	prg8(nes, 0xE000, -1);
	static const enum Mirroring mirrors[4] = { MIRROR_VERTICAL, MIRROR_HORIZONTAL, MIRROR_SCREEN_A, MIRROR_SCREEN_B };
	nesSetMirroring(nes, mirrors[f->regs[12] & 3]);
}

static void fme7Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Fme7* f = STATE(Fme7);
	// The counter and the sound as they are at this write; the IRQ's quiet stretch is worked out again
	// after it
	nesBoardWriteSync(nes);
	if (address >= 0xC000) {
		if (address < 0xE000) {
			f->audio.address = value;
		} else {
			sunsoft5bWrite(&f->audio, value);
		}
		return;
	}
	switch (address & 0xE000) {
	case 0x8000:
		f->command = value & 15;
		return;
	case 0xA000:
		f->regs[f->command] = value;
		switch (f->command) {
		case 13:
			f->irqEnabled = value & 1;
			f->counting = value & 0x80;
			nesSetIrq(nes, IRQ_MAPPER, false);
			return;
		case 14:
			f->counter = (f->counter & 0xFF00) | value;
			return;
		case 15:
			f->counter = (f->counter & 0x00FF) | (value << 8);
			return;
		}
		fme7Sync(nes);
		return;
	}
}

// The counter and the sound through cycles CPU cycles: the counter counts down, the IRQ on its wrap
// (on the last cycle, as fme7Quiet() keeps it there); the sound steps once every 16 cycles and holds
// its level between
static void fme7Cycles(struct NES* nes, int cycles) {
	struct Fme7* f = STATE(Fme7);
	if (f->counting) {
		bool const wraps = (int) f->counter < cycles;
		f->counter = (uint16_t) (f->counter - cycles);
		if (wraps && f->irqEnabled) {
			nesSetIrq(nes, IRQ_MAPPER, true);
		}
	}
	cartLevelsStart(nes, cycles);
	struct Sunsoft5b* a = &f->audio;
	while (cycles > 0) {
		int hold = 15 - a->divider;
		hold = hold < 0 ? 0 : hold < cycles ? hold : cycles;
		a->divider = (uint8_t) (a->divider + hold);
		cartLevelsPut(nes, sunsoft5bOutput(a), hold);
		cycles -= hold;
		if (cycles) {
			sunsoft5bCycle(a);
			cartLevelsPut(nes, sunsoft5bOutput(a), 1);
			cycles--;
		}
	}
}

static int fme7Quiet(struct NES* nes) {
	struct Fme7* f = STATE(Fme7);
	return f->counting && f->irqEnabled && f->counter < 0xFFFE ? f->counter : 0xFFFE;
}

static int32_t boardAudioSum(struct NES* nes, uint64_t first, uint64_t last, float sides[2]) {
	(void) nes;
	return cartLevelsSum(first, last, sides);
}

static int fme7Voices(struct NES* nes, uint8_t* ids, int* levels) {
	int l[3];
	sunsoft5bLevels(&STATE(Fme7)->audio, l);
	return addVoices(ids, levels, 0, VOICE_5B_A, l, 3);
}

static void fme7Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Fme7));
		STATE(Fme7)->audio.noiseShift = 1;
	}
	fme7Sync(nes);
}

// A state's bools made 0 or 1, the command one of the 16 registers, and its sound's fields in range
static bool fme7Loaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	struct Fme7* f = STATE(Fme7);
	static const struct StateBool bools[] = { STATE_BOOL(struct Fme7, irqEnabled), STATE_BOOL(struct Fme7, counting) };
	stateBools(f, bools, sizeof(bools) / sizeof(bools[0]));
	f->command &= 15;
	sunsoft5bLoaded(&f->audio);
	return true;
}

const struct Board boardFme7 = {
	.name = "FME-7", .reset = fme7Reset, .write = fme7Write, .cpuCycles = fme7Cycles, .cpuQuiet = fme7Quiet,
	.audioSum = boardAudioSum, .voices = fme7Voices, .sync = fme7Sync, .loaded = fme7Loaded,
	.stateSize = sizeof(struct Fme7),
};

// Konami's IRQ (VRC4, VRC6, VRC7): a counter clocked every CPU cycle or every scanline's worth of
// them (341/3), reloading and raising the IRQ when it passes $FF
struct VrcIrq {
	uint8_t latch, counter, control;
	int16_t prescaler;
};

static void vrcIrqControl(struct NES* nes, struct VrcIrq* irq, uint8_t value) {
	irq->control = value & 7;
	if (value & 2) {
		irq->counter = irq->latch;
		irq->prescaler = 341;
	}
	nesSetIrq(nes, IRQ_MAPPER, false);
}

static void vrcIrqAck(struct NES* nes, struct VrcIrq* irq) {
	irq->control = (irq->control & ~2) | ((irq->control & 1) << 1);
	nesSetIrq(nes, IRQ_MAPPER, false);
}

static void vrcIrqCycle(struct NES* nes, struct VrcIrq* irq) {
	if (!(irq->control & 2)) {
		return;
	}
	if (!(irq->control & 4)) {
		irq->prescaler -= 3;
		if (irq->prescaler > 0) {
			return;
		}
		irq->prescaler += 341;
	}
	if (irq->counter == 0xFF) {
		irq->counter = irq->latch;
		nesSetIrq(nes, IRQ_MAPPER, true);
	} else {
		irq->counter++;
	}
}

// The counter through cycles CPU cycles at once; the IRQ comes on the last, if at all, as vrcIrqQuiet()
// keeps it there
static void vrcIrqCycles(struct NES* nes, struct VrcIrq* irq, int cycles) {
	for (int i = 0; i < cycles && (irq->control & 2); i++) {
		vrcIrqCycle(nes, irq);
	}
}

// Cycles that can pass before the counter raises the IRQ: one clock each in cycle mode; in scanline
// mode the first clock after the prescaler runs out, the others at least 113 cycles apart (341/3)
static int vrcIrqQuiet(const struct VrcIrq* irq) {
	if (!(irq->control & 2)) {
		return 0xFFFE;
	}
	int const steps = 0xFF - irq->counter;
	if (irq->control & 4) {
		return steps;
	}
	int const first = irq->prescaler > 0 ? (irq->prescaler + 2) / 3 : 1;
	int const quiet = first - 1 + steps * 113;
	return quiet < 0xFFFE ? quiet : 0xFFFE;
}

// VRC2 and VRC4 (21, 22, 23, 25): the boards wire different address lines to the chip's A0 and A1;
// with no submapper both candidates are ORed together
struct Vrc24 {
	uint8_t prg[2], mirroring, swap;
	uint16_t chr[8];
	struct VrcIrq irq;
};

struct VrcWiring {
	uint8_t a0, a1, a0b, a1b;
	bool vrc2;
	uint8_t chrShift;
};

static struct VrcWiring vrcWiring(const struct NES* nes) {
	int mapper = nes->cart.mapper, sub = nes->cart.submapper;
	switch (mapper) {
	case 21:
		return sub == 1 ? (struct VrcWiring) { 1, 2, 1, 2, false, 0 }
			: sub == 2 ? (struct VrcWiring) { 6, 7, 6, 7, false, 0 } : (struct VrcWiring) { 1, 2, 6, 7, false, 0 };
	case 22:
		return (struct VrcWiring) { 1, 0, 1, 0, true, 1 };
	case 23:
		return sub == 1 ? (struct VrcWiring) { 0, 1, 0, 1, false, 0 }
			: sub == 2 ? (struct VrcWiring) { 2, 3, 2, 3, false, 0 }
			: sub == 3 ? (struct VrcWiring) { 0, 1, 0, 1, true, 0 } : (struct VrcWiring) { 0, 1, 2, 3, false, 0 };
	default:
		return sub == 1 ? (struct VrcWiring) { 1, 0, 1, 0, false, 0 }
			: sub == 2 ? (struct VrcWiring) { 3, 2, 3, 2, false, 0 }
			: sub == 3 ? (struct VrcWiring) { 1, 0, 1, 0, true, 0 } : (struct VrcWiring) { 1, 0, 3, 2, false, 0 };
	}
}

static void vrc24Sync(struct NES* nes) {
	struct Vrc24* v = STATE(Vrc24);
	struct VrcWiring w = vrcWiring(nes);
	if (v->swap & 2) {
		prg8(nes, 0x8000, -2);
		prg8(nes, 0xC000, v->prg[0]);
	} else {
		prg8(nes, 0x8000, v->prg[0]);
		prg8(nes, 0xC000, -2);
	}
	prg8(nes, 0xA000, v->prg[1]);
	prg8(nes, 0xE000, -1);
	for (int i = 0; i < 8; i++) {
		chr1(nes, i * 0x400, v->chr[i] >> w.chrShift);
	}
	if (w.vrc2) {
		nesSetMirroring(nes, (v->mirroring & 1) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
	} else {
		static const enum Mirroring mirrors[4] = { MIRROR_VERTICAL, MIRROR_HORIZONTAL, MIRROR_SCREEN_A,
			MIRROR_SCREEN_B };
		nesSetMirroring(nes, mirrors[v->mirroring & 3]);
	}
}

static void vrc24Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Vrc24* v = STATE(Vrc24);
	if (address < 0x8000) {
		return;
	}
	// The counter as it is at this write; its quiet stretch is worked out again after it
	nesBoardWriteSync(nes);
	struct VrcWiring w = vrcWiring(nes);
	int sub = (((address >> w.a0) | (address >> w.a0b)) & 1) | ((((address >> w.a1) | (address >> w.a1b)) & 1) << 1);
	switch (address & 0xF000) {
	case 0x8000:
		v->prg[0] = value & 0x1F;
		break;
	case 0x9000:
		if (w.vrc2 || sub < 2) {
			v->mirroring = value;
		} else {
			v->swap = value;
		}
		break;
	case 0xA000:
		v->prg[1] = value & 0x1F;
		break;
	case 0xF000:
		if (w.vrc2) {
			return;
		}
		switch (sub) {
		case 0:
			v->irq.latch = (v->irq.latch & 0xF0) | (value & 15);
			break;
		case 1:
			v->irq.latch = (v->irq.latch & 0x0F) | (value << 4);
			break;
		case 2:
			vrcIrqControl(nes, &v->irq, value);
			break;
		case 3:
			vrcIrqAck(nes, &v->irq);
			break;
		}
		return;
	default: {
		int index = (((address >> 12) - 0xB) << 1) | (sub >> 1);
		if (sub & 1) {
			v->chr[index] = (v->chr[index] & 0x0F) | ((value & 0x1F) << 4);
		} else {
			v->chr[index] = (v->chr[index] & 0x1F0) | (value & 15);
		}
		break;
	}
	}
	vrc24Sync(nes);
}

static void vrc24Cycles(struct NES* nes, int cycles) {
	vrcIrqCycles(nes, &STATE(Vrc24)->irq, cycles);
}

static int vrc24Quiet(struct NES* nes) {
	return vrcIrqQuiet(&STATE(Vrc24)->irq);
}

static void vrc24Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Vrc24));
	}
	wram8(nes);
	vrc24Sync(nes);
}

const struct Board boardVrc24 = {
	.name = "VRC2/VRC4", .reset = vrc24Reset, .write = vrc24Write, .cpuCycles = vrc24Cycles, .cpuQuiet = vrc24Quiet, .sync = vrc24Sync,
	.stateSize = sizeof(struct Vrc24),
};

// VRC2 alone has no IRQ, so it skips the per-cycle clock
const struct Board boardVrc2 = {
	.name = "VRC2", .reset = vrc24Reset, .write = vrc24Write, .sync = vrc24Sync, .stateSize = sizeof(struct Vrc24),
};

// Taito TC0190 (33)
struct Tc0190 {
	uint8_t prg[2], chr[6], mirroring;
};

static void tc0190Sync(struct NES* nes) {
	struct Tc0190* t = STATE(Tc0190);
	prg8(nes, 0x8000, t->prg[0]);
	prg8(nes, 0xA000, t->prg[1]);
	prg8(nes, 0xC000, -2);
	prg8(nes, 0xE000, -1);
	chr2(nes, 0x0000, t->chr[0]);
	chr2(nes, 0x0800, t->chr[1]);
	for (int i = 0; i < 4; i++) {
		chr1(nes, 0x1000 + i * 0x400, t->chr[2 + i]);
	}
	nesSetMirroring(nes, t->mirroring ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
}

static void tc0190Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Tc0190* t = STATE(Tc0190);
	switch (address & 0xA003) {
	case 0x8000:
		t->prg[0] = value & 0x3F;
		t->mirroring = value & 0x40;
		break;
	case 0x8001:
		t->prg[1] = value & 0x3F;
		break;
	case 0x8002:
	case 0x8003:
		t->chr[address & 1] = value;
		break;
	case 0xA000:
	case 0xA001:
	case 0xA002:
	case 0xA003:
		t->chr[2 + (address & 3)] = value;
		break;
	default:
		return;
	}
	tc0190Sync(nes);
}

static void tc0190Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Tc0190));
	}
	tc0190Sync(nes);
}

const struct Board boardTc0190 = {
	.name = "TC0190", .reset = tc0190Reset, .write = tc0190Write, .sync = tc0190Sync,
	.stateSize = sizeof(struct Tc0190),
};

// Jaleco SS88006 (18): registers written a nibble at a time, a down-counting IRQ of 4 to 16 bits
struct Ss88006 {
	uint8_t prg[3], chr[8], mirroring, control;
	uint16_t reload, counter;
};

static void ss88006Sync(struct NES* nes) {
	struct Ss88006* s = STATE(Ss88006);
	for (int i = 0; i < 3; i++) {
		prg8(nes, 0x8000 + i * 0x2000, s->prg[i]);
	}
	prg8(nes, 0xE000, -1);
	for (int i = 0; i < 8; i++) {
		chr1(nes, i * 0x400, s->chr[i]);
	}
	static const enum Mirroring mirrors[4] = { MIRROR_HORIZONTAL, MIRROR_VERTICAL, MIRROR_SCREEN_A, MIRROR_SCREEN_B };
	nesSetMirroring(nes, mirrors[s->mirroring & 3]);
}

static inline void setNibble(uint8_t* reg, int high, uint8_t value) {
	*reg = high ? (*reg & 0x0F) | ((value & 15) << 4) : (*reg & 0xF0) | (value & 15);
}

static void ss88006Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Ss88006* s = STATE(Ss88006);
	// The counter as it is at this write; its quiet stretch is worked out again after it
	nesBoardWriteSync(nes);
	int a = address & 0xF003;
	if (a >= 0x8000 && a < 0x9002) {
		int index = ((a - 0x8000) >> 11) | ((a >> 1) & 1);
		setNibble(&s->prg[index > 2 ? 2 : index], a & 1, value);
	} else if (a >= 0xA000 && a < 0xE000) {
		int index = (((a >> 12) - 0xA) << 1) | ((a >> 1) & 1);
		setNibble(&s->chr[index], a & 1, value);
	} else if (a >= 0xE000 && a <= 0xE003) {
		int shift = (a & 3) * 4;
		s->reload = (s->reload & ~(15 << shift)) | ((value & 15) << shift);
		return;
	} else if (a == 0xF000) {
		s->counter = s->reload;
		nesSetIrq(nes, IRQ_MAPPER, false);
		return;
	} else if (a == 0xF001) {
		s->control = value;
		nesSetIrq(nes, IRQ_MAPPER, false);
		return;
	} else if (a == 0xF002) {
		s->mirroring = value;
	} else {
		return;
	}
	ss88006Sync(nes);
}

static uint16_t ss88006Mask(const struct Ss88006* s) {
	return (s->control & 8) ? 0x000F : (s->control & 4) ? 0x00FF : (s->control & 2) ? 0x0FFF : 0xFFFF;
}

// The counter's low bits (by the size chosen) through cycles CPU cycles: down while enabled, the IRQ as
// they pass 0 (on the last cycle, as ss88006Quiet() keeps it there)
static void ss88006Cycles(struct NES* nes, int cycles) {
	struct Ss88006* s = STATE(Ss88006);
	if (!(s->control & 1)) {
		return;
	}
	uint16_t const mask = ss88006Mask(s);
	int const low = s->counter & mask;
	if (cycles > low) {
		nesSetIrq(nes, IRQ_MAPPER, true);
	}
	s->counter = (uint16_t) ((s->counter & ~mask) | ((low - cycles) & mask));
}

static int ss88006Quiet(struct NES* nes) {
	struct Ss88006* s = STATE(Ss88006);
	if (!(s->control & 1)) {
		return 0xFFFE;
	}
	int const low = s->counter & ss88006Mask(s);
	return low < 0xFFFE ? low : 0xFFFE;
}

static void ss88006Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Ss88006));
	}
	wram8(nes);
	ss88006Sync(nes);
}

const struct Board boardSs88006 = {
	.name = "SS88006", .reset = ss88006Reset, .write = ss88006Write, .cpuCycles = ss88006Cycles, .cpuQuiet = ss88006Quiet, .sync = ss88006Sync,
	.stateSize = sizeof(struct Ss88006),
};

// Namco 163 (19) and 175/340 (210): 1 KB CHR banks that can be CIRAM, a 15-bit IRQ counter and
// 128 bytes of RAM that hold the wavetable channels
struct Namco163 {
	uint8_t chr[8], nt[4], prg[3];
	uint16_t counter;
	struct Namco163Sound sound;
	uint8_t mirroring;
};

// The RAM through the data port, stepping the address when it's set to
// The address steps up to $7F and stops there; it doesn't wrap
static void namco163Step(struct Namco163Sound* n) {
	if ((n->address & 0x80) && (n->address & 0x7F) != 0x7F) {
		n->address++;
	}
}

uint8_t namco163SoundRead(struct Namco163Sound* n) {
	uint8_t value = n->ram[n->address & 0x7F];
	namco163Step(n);
	return value;
}

void namco163SoundWrite(struct Namco163Sound* n, uint8_t value) {
	n->ram[n->address & 0x7F] = value;
	namco163Step(n);
}

// One channel stepped every 15 cycles, from the last down
void namco163SoundCycle(struct Namco163Sound* n, bool disabled) {
	if (++n->tick < 15 || disabled) {
		return;
	}
	n->tick = 0;
	int channels = ((n->ram[0x7F] >> 4) & 7) + 1;
	int c = 7 - n->channel;
	uint8_t* r = &n->ram[0x40 + c * 8];
	uint32_t freq = r[0] | (r[2] << 8) | ((r[4] & 3) << 16);
	uint32_t length = (256 - (r[4] & 0xFC)) << 16;
	uint32_t phase = r[1] | (r[3] << 8) | (r[5] << 16);
	phase = (phase + freq) % length;
	r[1] = phase;
	r[3] = phase >> 8;
	r[5] = phase >> 16;
	uint8_t index = ((phase >> 16) + r[6]) & 0xFF;
	int sample = (n->ram[index >> 1] >> ((index & 1) * 4)) & 15;
	n->output[c] = (sample - 8) * (r[7] & 15);
	n->channel = (n->channel + 1) % channels;
}

void namco163SoundLoaded(struct Namco163Sound* n) {
	n->channel &= 7;
}

// The channels' levels, wave 1 (registers at $78) first: each held output scaled by gain and shared
// among the channels playing, as the chip takes turns at them; 0 for those not playing. The chip's
// output is their sum.
void namco163SoundLevels(const struct Namco163Sound* n, int gain, int out[8]) {
	int const channels = ((n->ram[0x7F] >> 4) & 7) + 1;
	for (int i = 0; i < 8; i++) {
		int const c = 7 - i;
		out[i] = i < channels ? n->output[c] * gain / channels : 0;
	}
}

int namco163SoundOutput(const struct Namco163Sound* n, int gain) {
	int levels[8], sum = 0;
	namco163SoundLevels(n, gain, levels);
	for (int i = 0; i < 8; i++) {
		sum += levels[i];
	}
	return sum;
}

// Per output step, by how much louder than the 2A03 the board's N163 is (NESdev's mapper 19 submappers:
// 3 is 11-13 dB, 4 16-17 dB, 5 18-19.5 dB, the middle of each), against the loudest 2A03 square. A
// full-volume square of one channel spans 225 steps; the 2A03's at volume 15 spans 5953. Boards that
// don't say (submapper 0) and NSFs get submapper 4's.
int namco163Gain(int submapper) {
	switch (submapper) {
	case 3:
		return 105; // 12 dB
	case 5:
		return 229; // 18.75 dB
	default:
		return 177; // 16.5 dB
	}
}

static void namco163Sync(struct NES* nes) {
	struct Namco163* n = STATE(Namco163);
	bool is163 = nes->cart.mapper == 19;
	for (int i = 0; i < 8; i++) {
		bool ciramAllowed = is163 && !(n->prg[1] & (i < 4 ? 0x40 : 0x80));
		if (ciramAllowed && n->chr[i] >= 0xE0) {
			nes->chrPages[i] = nes->ppu.ntRam + (n->chr[i] & 1) * 0x400;
			nes->chrWritable[i] = true;
		} else {
			chr1(nes, i * 0x400, n->chr[i]);
		}
	}
	if (is163) {
		for (int i = 0; i < 4; i++) {
			if (n->nt[i] >= 0xE0) {
				nesSetNametable(nes, i, nes->ppu.ntRam + (n->nt[i] & 1) * 0x400);
			} else {
				nesMapChr(nes, 0x2000 + i * 0x400, 0x400, n->nt[i]);
				nes->chrPages[12 + i] = nes->chrPages[8 + i];
				nes->chrWritable[8 + i] = nes->chrWritable[12 + i] = false;
			}
		}
	} else if (nes->cart.submapper == 2) {
		static const enum Mirroring mirrors[4] = { MIRROR_SCREEN_A, MIRROR_VERTICAL, MIRROR_SCREEN_B,
			MIRROR_HORIZONTAL };
		nesSetMirroring(nes, mirrors[n->prg[0] >> 6]);
	}
	for (int i = 0; i < 3; i++) {
		prg8(nes, 0x8000 + i * 0x2000, n->prg[i] & 0x3F);
	}
	prg8(nes, 0xE000, -1);
}

static bool hasNamco175Ram(const struct NES* nes) {
	return nes->cart.mapper == 210 && nes->cart.submapper == 1;
}

static uint8_t namco163Read(struct NES* nes, uint16_t address) {
	struct Namco163* n = STATE(Namco163);
	// Namco 175: 2 KB of RAM over $6000-$7FFF, read and written while $C000's bit 0 allows
	if (hasNamco175Ram(nes) && (address & 0xE000) == 0x6000) {
		return n->nt[0] & 1 ? nes->cart.wram[address & 0x7FF] : nes->cpu.openBus;
	}
	// The counter and the sound RAM as they are at this read
	nesBoardSync(nes);
	switch (address & 0xF800) {
	case 0x4800:
		return namco163SoundRead(&n->sound);
	case 0x5000:
		return n->counter & 0xFF;
	case 0x5800:
		return n->counter >> 8;
	}
	return nes->cpu.openBus;
}

static void namco163Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Namco163* n = STATE(Namco163);
	if (hasNamco175Ram(nes) && (address & 0xE000) == 0x6000) {
		if (n->nt[0] & 1) {
			nes->cart.wram[address & 0x7FF] = value;
		}
		return;
	}
	// The counter and the sound as they are at this write; the IRQ's quiet stretch is worked out again
	// after it
	nesBoardWriteSync(nes);
	switch (address & 0xF800) {
	case 0x4800:
		namco163SoundWrite(&n->sound, value);
		return;
	case 0x5000:
		n->counter = (n->counter & 0xFF00) | value;
		nesSetIrq(nes, IRQ_MAPPER, false);
		return;
	case 0x5800:
		n->counter = (n->counter & 0x00FF) | (value << 8);
		nesSetIrq(nes, IRQ_MAPPER, false);
		return;
	case 0xF800:
		n->sound.address = value;
		return;
	}
	if (address >= 0x8000 && address < 0xC000) {
		n->chr[(address - 0x8000) >> 11] = value;
	} else if (address >= 0xC000 && address < 0xE000) {
		n->nt[(address - 0xC000) >> 11] = value;
	} else if (address >= 0xE000 && address < 0xF800) {
		n->prg[(address - 0xE000) >> 11] = value;
	} else {
		return;
	}
	namco163Sync(nes);
}

static int namco163Audio(struct NES* nes);

// The counter and the sound through cycles CPU cycles: the counter counts up while enabled and stops
// at $7FFF with the IRQ (on the last cycle, as namco163Quiet() keeps it there); the sound steps a
// channel every 15 cycles and holds its level between
static void namco163Cycles(struct NES* nes, int cycles) {
	struct Namco163* n = STATE(Namco163);
	if ((n->counter & 0x8000) && (n->counter & 0x7FFF) != 0x7FFF) {
		int const left = 0xFFFF - n->counter;
		if (cycles >= left) {
			n->counter = 0xFFFF;
			nesSetIrq(nes, IRQ_MAPPER, true);
		} else {
			n->counter = (uint16_t) (n->counter + cycles);
		}
	}
	cartLevelsStart(nes, cycles);
	struct Namco163Sound* s = &n->sound;
	bool const disabled = n->prg[0] & 0x40;
	if (disabled) {
		// The tick counts on, past 15, and the channels hold
		s->tick = (uint8_t) (s->tick + cycles);
		cartLevelsPut(nes, namco163Audio(nes), cycles);
		return;
	}
	while (cycles > 0) {
		int hold = 14 - s->tick;
		hold = hold < 0 ? 0 : hold < cycles ? hold : cycles;
		s->tick = (uint8_t) (s->tick + hold);
		cartLevelsPut(nes, namco163Audio(nes), hold);
		cycles -= hold;
		if (cycles) {
			namco163SoundCycle(s, false);
			cartLevelsPut(nes, namco163Audio(nes), 1);
			cycles--;
		}
	}
}

static int namco163Quiet(struct NES* nes) {
	struct Namco163* n = STATE(Namco163);
	if ((n->counter & 0x8000) && (n->counter & 0x7FFF) != 0x7FFF) {
		return 0xFFFF - n->counter - 1;
	}
	return 0xFFFE;
}

// Mapper 19 only (210 has no sound), and not submappers 1 and 2, which say the board has none
static bool namco163Sounds(const struct NES* nes) {
	return nes->cart.mapper == 19 && nes->cart.submapper != 1 && nes->cart.submapper != 2;
}

static int namco163Audio(struct NES* nes) {
	if (!namco163Sounds(nes)) {
		return 0;
	}
	return namco163SoundOutput(&STATE(Namco163)->sound, namco163Gain(nes->cart.submapper));
}

static int namco163Voices(struct NES* nes, uint8_t* ids, int* levels) {
	int l[8] = { 0 };
	if (namco163Sounds(nes)) {
		namco163SoundLevels(&STATE(Namco163)->sound, namco163Gain(nes->cart.submapper), l);
	}
	return addVoices(ids, levels, 0, VOICE_N163_1, l, 8);
}

static void namco163Reset(struct NES* nes, bool hard) {
	if (hard) {
		// A battery keeps the sound RAM through a power cycle
		struct Namco163* n = STATE(Namco163);
		uint8_t ram[sizeof(n->sound.ram)];
		memcpy(ram, n->sound.ram, sizeof(ram));
		memset(nes->boardState, 0, sizeof(struct Namco163));
		if (nes->cart.mapper == 19 && nes->cart.battery) {
			memcpy(n->sound.ram, ram, sizeof(ram));
		}
	}
	if (nes->cart.mapper == 19) {
		nes->readHooks |= 1 << 4 | 1 << 5;
	}
	if (hasNamco175Ram(nes)) {
		// The RAM starts enabled, until $C000 says otherwise
		if (hard) {
			STATE(Namco163)->nt[0] = 1;
		}
		nesUnmapPrg(nes, 0x6000, 0x2000);
		nes->readHooks |= 1 << 6 | 1 << 7;
	} else {
		wram8(nes);
	}
	namco163Sync(nes);
}

// With a battery, the 128 bytes of sound RAM keep a game's save (some have no other)
static uint8_t* namco163BatteryRam(struct NES* nes, size_t* size) {
	if (nes->cart.mapper != 19 || !nes->cart.battery) {
		return NULL;
	}
	*size = sizeof(STATE(Namco163)->sound.ram);
	return STATE(Namco163)->sound.ram;
}

// Its sound, its CPU-clocked counter, its PRG banks and the 175's RAM don't touch the PPU: only the CHR
// and name table registers at $8000-$DFFF, and the top bits of $E000 (the 340's mirroring) and $E800
// (the 163's CHR RAM) changing
static bool namco163WritesFollowPpu(struct NES* nes, uint16_t address, uint8_t value) {
	if (address >= 0x8000 && address < 0xE000) {
		return true;
	}
	if (address >= 0xE000 && address < 0xF000) {
		return ((value ^ STATE(Namco163)->prg[(address >> 11) & 1]) & 0xC0) != 0;
	}
	return false;
}

// A state's sound channel one of the 8
static bool namco163Loaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	namco163SoundLoaded(&STATE(Namco163)->sound);
	return true;
}

const struct Board boardNamco163 = {
	.name = "Namco 163", .reset = namco163Reset, .write = namco163Write, .writesFollowPpu = namco163WritesFollowPpu,
	.read = namco163Read,
	.cpuCycles = namco163Cycles, .cpuQuiet = namco163Quiet, .audioSum = boardAudioSum, .voices = namco163Voices, .sync = namco163Sync,
	.loaded = namco163Loaded, .stateSize = sizeof(struct Namco163), .batteryRam = namco163BatteryRam,
};

const struct Board boardNamco175 = {
	.name = "Namco 175/340", .reset = namco163Reset, .write = namco163Write, .read = namco163Read, .sync = namco163Sync,
	.loaded = namco163Loaded, .stateSize = sizeof(struct Namco163),
};

// VRC1 (75): 4 KB CHR banks with their fifth bits in the mirroring register
struct Vrc1 {
	uint8_t prg[3], chr[2], control;
};

static void vrc1Sync(struct NES* nes) {
	struct Vrc1* v = STATE(Vrc1);
	for (int i = 0; i < 3; i++) {
		prg8(nes, 0x8000 + i * 0x2000, v->prg[i]);
	}
	prg8(nes, 0xE000, -1);
	chr4(nes, 0x0000, (v->chr[0] & 15) | ((v->control & 2) << 3));
	chr4(nes, 0x1000, (v->chr[1] & 15) | ((v->control & 4) << 2));
	if (nes->cart.mirroring != MIRROR_FOUR) {
		nesSetMirroring(nes, (v->control & 1) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
	}
}

static void vrc1Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Vrc1* v = STATE(Vrc1);
	switch (address & 0xF000) {
	// The chip has 4 PRG bits; the rest reach the larger ROMs re-releases use, and wrap to the same
	// banks on the original carts
	case 0x8000:
		v->prg[0] = value;
		break;
	case 0x9000:
		v->control = value;
		break;
	case 0xA000:
		v->prg[1] = value;
		break;
	case 0xC000:
		v->prg[2] = value;
		break;
	case 0xE000:
		v->chr[0] = value;
		break;
	case 0xF000:
		v->chr[1] = value;
		break;
	default:
		return;
	}
	vrc1Sync(nes);
}

static void vrc1Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Vrc1));
	}
	vrc1Sync(nes);
}

const struct Board boardVrc1 = {
	.name = "VRC1", .reset = vrc1Reset, .write = vrc1Write, .sync = vrc1Sync, .stateSize = sizeof(struct Vrc1),
};

// VRC3 (73): a 16 KB PRG bank and a 16-bit (or 8-bit) up-counting IRQ
struct Vrc3 {
	uint8_t prg, control;
	uint16_t latch, counter;
};

static void vrc3Sync(struct NES* nes) {
	prg16(nes, 0x8000, STATE(Vrc3)->prg);
	prg16(nes, 0xC000, -1);
}

static void vrc3Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Vrc3* v = STATE(Vrc3);
	// The counter as it is at this write; its quiet stretch is worked out again after it
	nesBoardWriteSync(nes);
	if (address >= 0x8000 && address < 0xC000) {
		int shift = ((address >> 12) - 8) * 4;
		v->latch = (v->latch & ~(15 << shift)) | ((value & 15) << shift);
		return;
	}
	switch (address & 0xF000) {
	case 0xC000:
		v->control = value & 7;
		if (value & 2) {
			v->counter = v->latch;
		}
		nesSetIrq(nes, IRQ_MAPPER, false);
		break;
	case 0xD000:
		v->control = (v->control & ~2) | ((v->control & 1) << 1);
		nesSetIrq(nes, IRQ_MAPPER, false);
		break;
	case 0xF000:
		v->prg = value & 7;
		vrc3Sync(nes);
		break;
	}
}

// Cycles before the counter wraps: its low byte in 8-bit mode, all 16 bits otherwise
static int vrc3Left(const struct Vrc3* v) {
	return (v->control & 4) ? 0x100 - (v->counter & 0xFF) : 0x10000 - v->counter;
}

// The counter through cycles CPU cycles: up while enabled, the IRQ and the latch as it wraps (on the
// last cycle, as vrc3Quiet() keeps it there)
static void vrc3Cycles(struct NES* nes, int cycles) {
	struct Vrc3* v = STATE(Vrc3);
	if (!(v->control & 2)) {
		return;
	}
	int const left = vrc3Left(v);
	bool const wraps = cycles >= left;
	if (v->control & 4) {
		uint8_t const low = wraps ? (uint8_t) (v->latch + (cycles - left)) : (uint8_t) (v->counter + cycles);
		v->counter = (uint16_t) ((v->counter & 0xFF00) | low);
	} else {
		v->counter = wraps ? (uint16_t) (v->latch + (cycles - left)) : (uint16_t) (v->counter + cycles);
	}
	if (wraps) {
		nesSetIrq(nes, IRQ_MAPPER, true);
	}
}

static int vrc3Quiet(struct NES* nes) {
	struct Vrc3* v = STATE(Vrc3);
	if (!(v->control & 2)) {
		return 0xFFFE;
	}
	int const left = vrc3Left(v) - 1;
	return left < 0xFFFE ? left : 0xFFFE;
}

static void vrc3Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Vrc3));
	}
	wram8(nes);
	vrc3Sync(nes);
}

const struct Board boardVrc3 = {
	.name = "VRC3", .reset = vrc3Reset, .write = vrc3Write, .cpuCycles = vrc3Cycles, .cpuQuiet = vrc3Quiet, .sync = vrc3Sync,
	.stateSize = sizeof(struct Vrc3),
};

// VRC6 (24, and 26 with A0 and A1 swapped): two pulse channels and a sawtooth beside the APU
struct Vrc6 {
	uint8_t prg[2], chr[8], banking;
	struct VrcIrq irq;
	struct Vrc6Sound sound;
};

// A pulse's (channel 0 and 1) or the sawtooth's (2) register 0 to 2
void vrc6SoundWrite(struct Vrc6Sound* v, int channel, int reg, uint8_t value) {
	if (reg == 3) {
		v->frequency = value & 7;
	} else if (channel < 2) {
		struct Vrc6Pulse* p = &v->pulse[channel];
		if (reg == 0) {
			p->control = value;
		} else if (reg == 1) {
			p->period = (p->period & 0xF00) | value;
		} else {
			p->period = (p->period & 0x0FF) | ((value & 15) << 8);
			p->enabled = value & 0x80;
			if (!p->enabled) {
				p->step = 0;
			}
		}
	} else if (reg == 0) {
		v->sawRate = value & 0x3F;
	} else if (reg == 1) {
		v->sawPeriod = (v->sawPeriod & 0xF00) | value;
	} else {
		v->sawPeriod = (v->sawPeriod & 0x0FF) | ((value & 15) << 8);
		v->sawEnabled = value & 0x80;
		if (!v->sawEnabled) {
			v->sawStep = 0;
			v->sawAccumulator = 0;
		}
	}
}

void vrc6SoundCycle(struct Vrc6Sound* v) {
	// $9003: halted, or the periods shifted right 4 bits (16 times as fast) or 8 (256 times)
	if (v->frequency & 1) {
		return;
	}
	int const shift = (v->frequency & 4) ? 8 : (v->frequency & 2) ? 4 : 0;
	for (int i = 0; i < 2; i++) {
		struct Vrc6Pulse* p = &v->pulse[i];
		if (p->enabled && p->timer-- == 0) {
			p->timer = p->period >> shift;
			p->step = (p->step + 1) & 15;
		}
	}
	if (v->sawEnabled && v->sawTimer-- == 0) {
		v->sawTimer = v->sawPeriod >> shift;
		if (++v->sawStep == 14) {
			v->sawStep = 0;
			v->sawAccumulator = 0;
		} else if (!(v->sawStep & 1)) {
			v->sawAccumulator += v->sawRate;
		}
	}
}

// The sound through cycles CPU cycles, its level put in runs: it changes only as a timer reloads
static void vrc6SoundRun(struct NES* nes, struct Vrc6Sound* v, int cycles) {
	while (cycles > 0) {
		// Cycles before the next reload: a timer at t reloads on the cycle after t more
		int hold = cycles;
		bool const running = !(v->frequency & 1);
		if (running) {
			for (int i = 0; i < 2; i++) {
				if (v->pulse[i].enabled && v->pulse[i].timer < hold) {
					hold = v->pulse[i].timer;
				}
			}
			if (v->sawEnabled && v->sawTimer < hold) {
				hold = v->sawTimer;
			}
			for (int i = 0; i < 2; i++) {
				if (v->pulse[i].enabled) {
					v->pulse[i].timer = (uint16_t) (v->pulse[i].timer - hold);
				}
			}
			if (v->sawEnabled) {
				v->sawTimer = (uint16_t) (v->sawTimer - hold);
			}
		}
		cartLevelsPut(nes, vrc6SoundOutput(v), hold);
		cycles -= hold;
		if (cycles) {
			vrc6SoundCycle(v);
			cartLevelsPut(nes, vrc6SoundOutput(v), 1);
			cycles--;
		}
	}
}

// The two pulses' and the sawtooth's levels; the chip's output is their sum
void vrc6SoundLevels(const struct Vrc6Sound* v, int out[3]) {
	for (int i = 0; i < 2; i++) {
		const struct Vrc6Pulse* p = &v->pulse[i];
		bool high = p->enabled && ((p->control & 0x80) || p->step <= ((p->control >> 4) & 7));
		out[i] = high ? (p->control & 15) * 380 : 0;
	}
	out[2] = v->sawEnabled ? (v->sawAccumulator >> 3) * 380 : 0;
}

void vrc6SoundLoaded(struct Vrc6Sound* v) {
	static const struct StateBool pulse[] = { STATE_BOOL(struct Vrc6Pulse, enabled) };
	static const struct StateBool bools[] = { STATE_BOOL(struct Vrc6Sound, sawEnabled) };
	for (int i = 0; i < 2; i++) {
		stateBools(&v->pulse[i], pulse, sizeof(pulse) / sizeof(pulse[0]));
	}
	stateBools(v, bools, sizeof(bools) / sizeof(bools[0]));
}

int vrc6SoundOutput(const struct Vrc6Sound* v) {
	int levels[3];
	vrc6SoundLevels(v, levels);
	return levels[0] + levels[1] + levels[2];
}

static void vrc6Sync(struct NES* nes) {
	struct Vrc6* v = STATE(Vrc6);
	prg16(nes, 0x8000, v->prg[0]);
	prg8(nes, 0xC000, v->prg[1]);
	prg8(nes, 0xE000, -1);
	for (int i = 0; i < 8; i++) {
		chr1(nes, i * 0x400, v->chr[i]);
	}
	static const enum Mirroring mirrors[4] = { MIRROR_VERTICAL, MIRROR_HORIZONTAL, MIRROR_SCREEN_A, MIRROR_SCREEN_B };
	nesSetMirroring(nes, mirrors[(v->banking >> 2) & 3]);
	if (v->banking & 0x80) {
		wram8(nes);
	} else {
		nesUnmapPrg(nes, 0x6000, 0x2000);
	}
}

static void vrc6Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Vrc6* v = STATE(Vrc6);
	if (address < 0x8000) {
		return;
	}
	// The IRQ counter and the sound as they are at this write; the IRQ's quiet stretch is worked out
	// again after it
	nesBoardWriteSync(nes);
	int sub = nes->cart.mapper == 26 ? ((address & 1) << 1) | ((address >> 1) & 1) : address & 3;
	switch (address & 0xF000) {
	case 0x8000:
		v->prg[0] = value & 15;
		break;
	case 0x9000:
	case 0xA000:
	case 0xB000:
		if (sub < 3 || (address & 0xF000) == 0x9000) {
			// $9000-$9002, $A000-$A002, $B000-$B002 and $9003 (frequency control)
			vrc6SoundWrite(&v->sound, (address >> 12) - 9, sub, value);
			return;
		}
		if ((address & 0xF000) != 0xB000) {
			return;
		}
		v->banking = value;
		break;
	case 0xC000:
		v->prg[1] = value & 0x1F;
		break;
	case 0xD000:
	case 0xE000:
		v->chr[((address >> 12) - 0xD) * 4 + sub] = value;
		break;
	case 0xF000:
		if (sub == 0) {
			v->irq.latch = value;
		} else if (sub == 1) {
			vrcIrqControl(nes, &v->irq, value);
		} else if (sub == 2) {
			vrcIrqAck(nes, &v->irq);
		}
		return;
	}
	vrc6Sync(nes);
}

static void vrc6Cycles(struct NES* nes, int cycles) {
	struct Vrc6* v = STATE(Vrc6);
	vrcIrqCycles(nes, &v->irq, cycles);
	cartLevelsStart(nes, cycles);
	vrc6SoundRun(nes, &v->sound, cycles);
}

static int vrc6Quiet(struct NES* nes) {
	return vrcIrqQuiet(&STATE(Vrc6)->irq);
}

static int vrc6Voices(struct NES* nes, uint8_t* ids, int* levels) {
	int l[3];
	vrc6SoundLevels(&STATE(Vrc6)->sound, l);
	return addVoices(ids, levels, 0, VOICE_VRC6_PULSE1, l, 3);
}

static void vrc6Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Vrc6));
	}
	vrc6Sync(nes);
}

// A state's sound bools made 0 or 1
static bool vrc6Loaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	vrc6SoundLoaded(&STATE(Vrc6)->sound);
	return true;
}

const struct Board boardVrc6 = {
	.name = "VRC6", .reset = vrc6Reset, .write = vrc6Write, .cpuCycles = vrc6Cycles, .cpuQuiet = vrc6Quiet, .audioSum = boardAudioSum,
	.voices = vrc6Voices,
	.sync = vrc6Sync, .loaded = vrc6Loaded, .stateSize = sizeof(struct Vrc6),
};

// VRC7 (85): VRC6's banking layout with an FM synthesizer, Arqulators' OPLL (snd/opll) as the VRC7 has
// it, with six voices and its own 15 instruments, at its own rate (3.58 MHz / 72, once every 36 CPU
// cycles). States keep the synthesizer's own state too.
#define OPLL_NAME(x) vrc7Opll##x
#define OPLL_ROM opllRomVrc7
#define OPLL_VOICES 6
#include "opll.h"
#include "opll.inc"

struct Vrc7 {
	uint8_t prg[3], chr[8], control;
	struct VrcIrq irq;
	struct Vrc7Sound sound;
};

static struct Opll opll;
static bool opllMade;

void vrc7SoundReset(struct Vrc7Sound* v, bool hard) {
	if (hard) {
		memset(v, 0, sizeof(*v));
	}
	if (hard || !opllMade) {
		vrc7OpllPower(&opll);
		opllMade = true;
	}
}

// An OPLL in a state: OPLL_MARK, struct Opll, then 0xFF to OPLL_STATE bytes. That many is what arqNES 1.8
// and before took, whose chip was emu2413, so that states keep their size; theirs begin with the register
// last addressed, never the mark. (1.8 refuses these: the 0xFFs are slot types there are none of.)
enum { OPLL_STATE = 880 };
static const uint8_t opllMark[4] = { 'O', 'P', 'L', 'L' };

// The next field of an emu2413 state
static uint32_t opllField(const uint8_t** data, unsigned size) {
	uint32_t value = 0;
	for (unsigned i = 0; i < size; i++) {
		value |= (uint32_t) *(*data)++ << i * 8;
	}
	return value;
}

// The chip as emu2413 1.6.4's fields leave it: its registers, its counters and where its voices were
static void opllFromEmu2413(struct Opll* y, const uint8_t* data) {
	memset(y, 0, sizeof(*y));
	memset(y->gain, 100, sizeof(y->gain));
	y->address = (uint8_t) opllField(&data, 4);
	opllField(&data, 4);  // out_time
	memcpy(y->regs, data, sizeof(y->regs));
	data += sizeof(y->regs);
	y->regs[0x0F] = (uint8_t) opllField(&data, 1);
	opllField(&data, 4);  // slot_key_status
	opllField(&data, 1);  // rhythm_mode
	y->clock = (uint16_t) opllField(&data, 4);
	y->vibratoClock = opllField(&data, 4) & 0x1FFF;
	y->tremoloClock = (uint16_t) (opllField(&data, 4) % (210 * 64));
	opllField(&data, 1);  // lfo_am
	y->noise = opllField(&data, 4);
	data += 1 + 9 * 4 + 2 * 13 * 4;  // short_noise, the voices' instruments, the custom one's fields
	for (int i = 0; i < 9; i++) {
		y->levels[i] = (int16_t) -(int16_t) opllField(&data, 2);
	}
	data += (14 - 9) * 2 + 2 * 2;  // the drums' levels, the mix
	for (int i = 0; i < 18; i++) {
		struct OpllSlot* s = &y->slots[i];
		static const uint8_t states[5] = { OPLL_ATTACK, OPLL_DECAY, OPLL_SUSTAIN, OPLL_RELEASE, OPLL_DAMP };
		opllField(&data, 1);  // type
		s->output = (int16_t) ((int32_t) opllField(&data, 4) >> 1);
		s->prior = (int16_t) ((int32_t) opllField(&data, 4) >> 1);
		s->phase = opllField(&data, 4);
		data += 4 + 1 + 2 + 2 + 1;  // pg_out, pg_keep, blk_fnum, fnum, blk
		uint32_t const state = opllField(&data, 1);
		s->state = state < 5 ? states[state] : OPLL_RELEASE;
		opllField(&data, 4);  // volume
		s->key = opllField(&data, 1) & 1;
		opllField(&data, 1);  // sus_flag
		uint32_t const envelope = opllField(&data, 4);
		s->envelope = (uint8_t) (envelope < 127 ? envelope : 127);
	}
}

size_t opllState(struct Opll* y, uint8_t* data, bool load) {
	_Static_assert(sizeof(opllMark) + sizeof(struct Opll) < OPLL_STATE - 5 * 34, "An OPLL's state has outgrown its place");
	if (data && !load) {
		memset(data, 0xFF, OPLL_STATE);
		memcpy(data, opllMark, sizeof(opllMark));
		memcpy(data + sizeof(opllMark), y, sizeof(*y));
	} else if (data && !memcmp(data, opllMark, sizeof(opllMark))) {
		memcpy(y, data + sizeof(opllMark), sizeof(*y));
	} else if (data) {
		opllFromEmu2413(y, data);
	}
	return OPLL_STATE;
}

size_t vrc7SoundState(uint8_t* data, bool load) {
	size_t const size = opllState(&opll, data, load);
	if (data && load) {
		vrc7OpllLoaded(&opll);
	}
	return size;
}

// The VRC7 takes the custom instrument ($00-$07), the test register ($0F) and six channels' registers
// ($10-$15, $20-$25, $30-$35); it ignores the rest, the rhythm register and channels 6-8 among them
void vrc7SoundWrite(struct Vrc7Sound* v, uint8_t value) {
	uint8_t const a = v->address;
	bool const taken = a < 0x08 || a == 0x0F || ((a >= 0x10 && a < 0x40) && (a & 0x0F) < 6);
	if (taken) {
		vrc7OpllAddress(&opll, a);
		vrc7OpllWrite(&opll, value);
	}
}

// $E000 bit 6 set: the synthesizer silenced and its registers cleared, the tremolo LFO with them but
// not the vibrato LFO
void vrc7SoundSilence(void) {
	uint16_t const vibrato = opll.vibratoClock;
	vrc7OpllPower(&opll);
	opll.vibratoClock = vibrato;
}

// Each of the six channels' level, as the last sample had them; the chip's output is their sum, and its
// pin gives it upside down
void vrc7SoundLevels(const struct Vrc7Sound* v, bool silenced, int out[6]) {
	(void) v;
	for (int i = 0; i < 6; i++) {
		out[i] = silenced ? 0 : opll.levels[i] * -6;
	}
}

void vrc7SoundCycle(struct Vrc7Sound* v, bool silenced) {
	if (++v->clock == 36) {
		v->clock = 0;
		v->sample = silenced ? 0 : (int16_t) -vrc7OpllClock(&opll);
	}
}

void vrc7SoundLoaded(struct Vrc7Sound* v) {
	if (v->clock > 35) {
		v->clock = 0;
	}
}

int vrc7SoundOutput(const struct Vrc7Sound* v) {
	return v->sample * 6;
}

static void vrc7Banks(struct NES* nes) {
	struct Vrc7* v = STATE(Vrc7);
	for (int i = 0; i < 3; i++) {
		prg8(nes, 0x8000 + i * 0x2000, v->prg[i]);
	}
	prg8(nes, 0xE000, -1);
	for (int i = 0; i < 8; i++) {
		chr1(nes, i * 0x400, v->chr[i]);
	}
	static const enum Mirroring mirrors[4] = { MIRROR_VERTICAL, MIRROR_HORIZONTAL, MIRROR_SCREEN_A, MIRROR_SCREEN_B };
	nesSetMirroring(nes, mirrors[v->control & 3]);
	if (v->control & 0x80) {
		wram8(nes);
	} else {
		nesUnmapPrg(nes, 0x6000, 0x2000);
	}
}

static size_t vrc7SaveExtra(struct NES* nes, uint8_t* out) {
	return vrc7SoundState(out, false);
}

static void vrc7LoadExtra(struct NES* nes, const uint8_t* in) {
	vrc7SoundState((uint8_t*) in, true);
}

static void vrc7Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Vrc7* v = STATE(Vrc7);
	if (address < 0x8000) {
		return;
	}
	// The IRQ counter and the synthesizer as they are at this write; the IRQ's quiet stretch is worked
	// out again after it
	nesBoardWriteSync(nes);
	// The register select line: A4 on VRC7a, A3 on VRC7b, either without a submapper
	int line = nes->cart.submapper == 1 ? 0x08 : nes->cart.submapper == 2 ? 0x10 : 0x18;
	bool odd = address & line;
	switch (address & 0xF000) {
	case 0x8000:
		v->prg[odd] = value & 0x3F;
		break;
	case 0x9000:
		if (!odd) {
			v->prg[2] = value & 0x3F;
		} else if (v->control & 0x40) {
			// The sound held in reset: $9010 and $9030 writes are ignored
			return;
		} else if (address & 0x20) {
			vrc7SoundWrite(&v->sound, value);
			return;
		} else {
			v->sound.address = value;
			return;
		}
		break;
	case 0xA000:
	case 0xB000:
	case 0xC000:
	case 0xD000:
		v->chr[((address >> 12) - 0xA) * 2 + odd] = value;
		break;
	case 0xE000:
		if (odd) {
			v->irq.latch = value;
			return;
		}
		if ((value & 0x40) && !(v->control & 0x40)) {
			vrc7SoundSilence();
		}
		v->control = value;
		break;
	case 0xF000:
		if (odd) {
			vrcIrqAck(nes, &v->irq);
		} else {
			vrcIrqControl(nes, &v->irq, value);
		}
		return;
	}
	vrc7Banks(nes);
}

// The IRQ counter and the synthesizer through cycles CPU cycles, the sound held between the
// synthesizer's samples, one every 36 cycles
static void vrc7Cycles(struct NES* nes, int cycles) {
	struct Vrc7* v = STATE(Vrc7);
	vrcIrqCycles(nes, &v->irq, cycles);
	cartLevelsStart(nes, cycles);
	struct Vrc7Sound* s = &v->sound;
	bool const silenced = v->control & 0x40;
	while (cycles > 0) {
		int hold = 35 - s->clock;
		hold = hold < cycles ? hold : cycles;
		s->clock = (uint8_t) (s->clock + hold);
		cartLevelsPut(nes, vrc7SoundOutput(s), hold);
		cycles -= hold;
		if (cycles) {
			s->clock = 0;
			s->sample = silenced ? 0 : (int16_t) -vrc7OpllClock(&opll);
			cartLevelsPut(nes, vrc7SoundOutput(s), 1);
			cycles--;
		}
	}
}

static int vrc7Quiet(struct NES* nes) {
	return vrcIrqQuiet(&STATE(Vrc7)->irq);
}


static int vrc7Voices(struct NES* nes, uint8_t* ids, int* levels) {
	struct Vrc7* v = STATE(Vrc7);
	int l[6];
	vrc7SoundLevels(&v->sound, v->control & 0x40, l);
	return addVoices(ids, levels, 0, VOICE_VRC7_1, l, 6);
}

static void vrc7Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Vrc7));
	}
	vrc7SoundReset(&STATE(Vrc7)->sound, hard);
	vrc7Banks(nes);
}

// A state's sound clock within its 36 (the synthesizer's own state is put in range as it's loaded)
static bool vrc7Loaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	vrc7SoundLoaded(&STATE(Vrc7)->sound);
	return true;
}

const struct Board boardVrc7 = {
	.name = "VRC7", .reset = vrc7Reset, .write = vrc7Write, .cpuCycles = vrc7Cycles, .cpuQuiet = vrc7Quiet, .audioSum = boardAudioSum,
	.voices = vrc7Voices,
	.sync = vrc7Banks, .loaded = vrc7Loaded, .stateSize = sizeof(struct Vrc7), .saveExtra = vrc7SaveExtra,
	.loadExtra = vrc7LoadExtra,
};
