/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"
#include "par.h"
#include "genie.h"

#include <stddef.h>
#include <string.h>

// Save states: the machine as it is in memory, with the bank pointers written as which buffer and
// where in it, then the cartridge's work RAM and CHR RAM. A change in how the machine is laid out raises
// STATE_VERSION (nes.h) and needs a conversion for the states before it (state-v1.c).

struct StateHeader {
	uint32_t magic, version, size, prgCrc;
};

enum Buffer { BUF_NONE, BUF_PRG, BUF_CHR, BUF_WRAM, BUF_NT, BUF_EXTRA_NT, BUF_RAM, BUF_VRAM, BUFFERS };

// The buffers a page can lie in, by enum Buffer
static void buffers(struct NES* nes, uint8_t* base[BUFFERS], uint32_t size[BUFFERS]) {
	base[BUF_NONE] = NULL;
	size[BUF_NONE] = 0;
	base[BUF_PRG] = nes->cart.prg;
	size[BUF_PRG] = nes->cart.prgSize;
	base[BUF_CHR] = nes->cart.chr;
	size[BUF_CHR] = nes->cart.chrSize;
	base[BUF_WRAM] = nes->cart.wram;
	size[BUF_WRAM] = nes->cart.wramSize ? nes->cart.wramSize : 0x2000;
	base[BUF_NT] = nes->ppu.ntRam;
	size[BUF_NT] = sizeof(nes->ppu.ntRam);
	base[BUF_EXTRA_NT] = nes->cart.extraNt;
	size[BUF_EXTRA_NT] = sizeof(nes->cart.extraNt);
	base[BUF_RAM] = nes->ram;
	size[BUF_RAM] = sizeof(nes->ram);
	base[BUF_VRAM] = nes->cart.vram;
	size[BUF_VRAM] = nes->cart.vramSize;
}

// A pointer as a tag: the buffer in bits 24-26, the offset in bits 0-23 and 27-31 (512 MB; states from
// before the top bits held only 16 MB have them clear)
static uint32_t encode(struct NES* nes, const uint8_t* p) {
	uint8_t* base[BUFFERS];
	uint32_t size[BUFFERS];
	buffers(nes, base, size);
	if (!p) {
		return 0;
	}
	for (int i = 1; i < BUFFERS; i++) {
		if (base[i] && p >= base[i] && p < base[i] + size[i]) {
			uint32_t const offset = (uint32_t) (p - base[i]);
			return (uint32_t) i << 24 | (offset & 0xFFFFFF) | (offset >> 24) << 27;
		}
	}
	return 0;
}

// A tag as a pointer into this run's buffers, false unless a whole page (4 KB for the CPU's, 1 KB for
// the PPU's) lies in the buffer there: the pages are read and written anywhere in them
static bool decode(struct NES* nes, uint32_t tag, uint32_t page, uint8_t** p) {
	uint8_t* base[BUFFERS];
	uint32_t size[BUFFERS];
	buffers(nes, base, size);
	uint32_t const which = tag >> 24 & 7, offset = (tag & 0xFFFFFF) | (tag >> 27) << 24;
	*p = NULL;
	if (which == BUF_NONE) {
		return !offset;
	}
	if (which >= BUFFERS || !base[which] || offset > size[which] || size[which] - offset < page) {
		return false;
	}
	*p = base[which] + offset;
	return true;
}

static size_t wramSize(const struct NES* nes) {
	return nes->cart.wramSize ? nes->cart.wramSize : 0x2000;
}

static size_t extraSize(const struct NES* nes) {
	return nes->board->saveExtra ? nes->board->saveExtra((struct NES*) nes, NULL) : 0;
}

// The Game Genie's part, in every single board's state whether it's plugged in or not, so the state
// keeps its size as the Game Genie option plugs it in or out (RetroArch sizes run-ahead and rewind as
// the game loads). A state from before it (arqNES 1.1) still loads without the Game Genie.
static size_t genieSize(const struct NES* nes) {
	return nes->dual || nes->vsSub ? 0 : genieStateSize();
}

size_t nesStateSize(const struct NES* nes) {
	return sizeof(struct StateHeader) + sizeof(struct NES) + 32 * sizeof(uint32_t) + wramSize(nes) +
		(nes->cart.chrRam ? nes->cart.chrSize : 0) + nes->cart.vramSize + extraSize(nes) + parStateSize() + genieSize(nes);
}

// The sound as it goes out follows the frontend's mixer (each player's volumes, positions and mutes),
// so states leave it out and are the same whatever those are. Run-ahead and netplay load back states
// this run saved a moment ago: their sound comes back from here, so it goes on as it did. Any other
// state starts its sound settled (apuSettleAudio).
struct AudioOut {
	int32_t lastMix, level, accum, accumCount, hpPrev, hpOut, lpOut;
	int64_t phase;
	int32_t lastRight, accumRight, levelRight, rightHpPrev, rightHpOut, rightLpOut;
	// The changes not yet turned into samples (a state saved before the first frame has some)
	uint32_t changeCount;
	struct AudioChange changes[16];
};

static void audioOutGet(const struct NES* nes, struct AudioOut* a) {
	*a = (struct AudioOut) { nes->apu.lastMix, nes->audioLevel, nes->audioAccum, nes->audioAccumCount, nes->hpPrev,
		nes->hpOut, nes->lpOut, nes->audioPhase, nes->mixer.lastRight, nes->mixer.accumRight, nes->mixer.levelRight,
		nes->mixer.hpPrev, nes->mixer.hpOut, nes->mixer.lpOut, 0, { { 0, 0, 0 } } };
	if (nes->audioChangeCount <= sizeof(a->changes) / sizeof(a->changes[0])) {
		a->changeCount = nes->audioChangeCount;
		memcpy(a->changes, nes->audioChanges, a->changeCount * sizeof(a->changes[0]));
	}
}

static void audioOutPut(struct NES* nes, const struct AudioOut* a) {
	nes->apu.lastMix = a->lastMix;
	nes->audioLevel = a->level;
	nes->audioAccum = a->accum;
	nes->audioAccumCount = a->accumCount;
	nes->hpPrev = a->hpPrev;
	nes->hpOut = a->hpOut;
	nes->lpOut = a->lpOut;
	nes->audioPhase = a->phase;
	nes->mixer.lastRight = a->lastRight;
	nes->mixer.accumRight = a->accumRight;
	nes->mixer.levelRight = a->levelRight;
	nes->mixer.hpPrev = a->rightHpPrev;
	nes->mixer.hpOut = a->rightHpOut;
	nes->mixer.lpOut = a->rightLpOut;
	nes->audioChangeCount = a->changeCount;
	memcpy(nes->audioChanges, a->changes, a->changeCount * sizeof(a->changes[0]));
}

// The last saves' sound, by machine and master clock (newest last)
static struct {
	const struct NES* nes;
	uint64_t clock;
	struct AudioOut out;
} savedAudio[32];
static unsigned savedAudioCount;

bool nesSaveState(struct NES* nes, void* data, size_t size) {
	if (size < nesStateSize(nes)) {
		return false;
	}
	uint8_t* out = data;
	// Quiet cycles already run are counted first: loading drops any left uncounted (before the first
	// frame there can be some), and the run would go on a few cycles out from the one saved
	cpuSettle(nes);
	nesBoardSync(nes);
	// The game's pages, as the tags can name them; a cheat cartridge's go back over them after
	parUnmap(nes);
	genieUnmap(nes);
	struct StateHeader header = { STATE_MAGIC, STATE_VERSION, (uint32_t) sizeof(struct NES), nes->cart.prgCrc };
	memcpy(out, &header, sizeof(header));
	out += sizeof(header);
	memcpy(out, nes, sizeof(struct NES));
	// This run's pointers, and what loading keeps from the run (buttons, settings, mixer), are left
	// out: the same machine makes the same state wherever it runs, and a state loaded saves back the
	// same, as netplay's checks need
#define LEAVE_OUT(field) memset(out + offsetof(struct NES, field), 0, sizeof(((struct NES*) 0)->field))
	LEAVE_OUT(cart.prgSlot);
	LEAVE_OUT(cart.chrSlot);
	LEAVE_OUT(cart.vramSlot);
	LEAVE_OUT(cart.wramSlot);
	LEAVE_OUT(cart.miscSlot);
	LEAVE_OUT(cart.diskSlot);
	LEAVE_OUT(boardSlot);
	LEAVE_OUT(prgPagesSlot);
	LEAVE_OUT(chrPagesSlot);
	LEAVE_OUT(fdsBiosSlot);
	LEAVE_OUT(frameBufferSlot);
	LEAVE_OUT(audioOutSlot);
	LEAVE_OUT(dualSlot);
	LEAVE_OUT(vsSharedSlot);
	LEAVE_OUT(pads);
	LEAVE_OUT(boardPending);
	LEAVE_OUT(boardQuiet);
	LEAVE_OUT(mixer);
	LEAVE_OUT(busShown);
	LEAVE_OUT(input);
	LEAVE_OUT(exactTiming);
	LEAVE_OUT(exactPpu);
	LEAVE_OUT(dotPpu);
	LEAVE_OUT(jumper);
	LEAVE_OUT(powerRam);
	LEAVE_OUT(emulatorRules);
	LEAVE_OUT(diskByHand);
	LEAVE_OUT(powerClock);
	LEAVE_OUT(consoleSound);
	LEAVE_OUT(cheatPages);
	LEAVE_OUT(overclockLines);
	LEAVE_OUT(overclockPostRender);
	LEAVE_OUT(noSpriteLimit);
	LEAVE_OUT(audioCount);
	LEAVE_OUT(apu.lastMix);
	LEAVE_OUT(apu.stereo);
	LEAVE_OUT(audioPhase);
	LEAVE_OUT(audioAccum);
	LEAVE_OUT(audioAccumCount);
	LEAVE_OUT(audioLevel);
	LEAVE_OUT(audioChangeCount);
	LEAVE_OUT(audioChanges);
	LEAVE_OUT(hpPrev);
	LEAVE_OUT(hpOut);
	LEAVE_OUT(lpOut);
	LEAVE_OUT(audioCapacity);
	LEAVE_OUT(sampleRate);
	LEAVE_OUT(cheats);
	LEAVE_OUT(cheatCount);
	LEAVE_OUT(vsSub);
#undef LEAVE_OUT
	// Between frames the sound's changes are few or none, and it comes back whole
	if (nes->audioChangeCount <= sizeof(savedAudio[0].out.changes) / sizeof(savedAudio[0].out.changes[0])) {
		unsigned const slot = savedAudioCount++ % (sizeof(savedAudio) / sizeof(savedAudio[0]));
		savedAudio[slot].nes = nes;
		savedAudio[slot].clock = nes->masterClock;
		audioOutGet(nes, &savedAudio[slot].out);
	}
	out += sizeof(struct NES);
	uint32_t tags[32];
	for (int i = 0; i < 16; i++) {
		tags[i] = encode(nes, nes->prgPages[i]);
		tags[16 + i] = encode(nes, nes->chrPages[i]);
	}
	memcpy(out, tags, sizeof(tags));
	out += sizeof(tags);
	memcpy(out, nes->cart.wram, wramSize(nes));
	out += wramSize(nes);
	if (nes->cart.chrRam) {
		memcpy(out, nes->cart.chr, nes->cart.chrSize);
		out += nes->cart.chrSize;
	}
	if (nes->cart.vram) {
		memcpy(out, nes->cart.vram, nes->cart.vramSize);
		out += nes->cart.vramSize;
	}
	if (nes->board->saveExtra) {
		out += nes->board->saveExtra(nes, out);
	}
	parSaveState(out);
	out += parStateSize();
	if (genieSize(nes)) {
		genieSaveState(out);
	}
	parMap(nes);
	genieMap(nes);
	return true;
}

// ---- Loading. A state comes from a file, or from another console over netplay, so it's checked whole
// before any of it is taken (stateChecked), as a copy of the machine it would make: a state for another
// cartridge, or one the machine can't be in, is refused and leaves the machine as it was. What picks
// from a table, shifts, divides or counts toward a value it waits for is brought into the range the
// machine keeps it in, so a state the machine saved itself loads as it always has.

// The state's machine as it's checked, then taken
static struct NES checked;

// A machine but for the sound's changes not yet turned into samples, which a load takes from the run
// (audioOutPut); none past their count is read
static void copyMachine(struct NES* to, const void* from) {
	size_t const gap = offsetof(struct NES, audioChanges), after = gap + sizeof(to->audioChanges);
	memcpy(to, from, gap);
	memcpy((uint8_t*) to + after, (const uint8_t*) from + after, sizeof(struct NES) - after);
}

static bool within(int64_t value, int64_t low, int64_t high) {
	return value >= low && value <= high;
}

#define MACHINE_BOOL(field) STATE_BOOL(struct NES, field)
#define PULSE_BOOLS(n) \
	MACHINE_BOOL(apu.pulse[n].lengthHalt), MACHINE_BOOL(apu.pulse[n].constant), \
	MACHINE_BOOL(apu.pulse[n].sweepEnabled), MACHINE_BOOL(apu.pulse[n].sweepNegate), \
	MACHINE_BOOL(apu.pulse[n].sweepReload), MACHINE_BOOL(apu.pulse[n].envelopeStart), \
	MACHINE_BOOL(apu.pulse[n].second), MACHINE_BOOL(apu.pulse[n].enabled)

// Every bool a state sets (the run's own are put back from the run)
static const struct StateBool machineBools[] = {
	MACHINE_BOOL(cpu.needNmi), MACHINE_BOOL(cpu.prevNeedNmi), MACHINE_BOOL(cpu.runIrq),
	MACHINE_BOOL(cpu.prevRunIrq), MACHINE_BOOL(cpu.jammed), MACHINE_BOOL(cpu.nmiSampled),
	MACHINE_BOOL(ppu.oddFrame), MACHINE_BOOL(ppu.skippedDot), MACHINE_BOOL(ppu.resetting),
	MACHINE_BOOL(ppu.nmiEnabled), MACHINE_BOOL(ppu.increment32), MACHINE_BOOL(ppu.tall), MACHINE_BOOL(ppu.spriteTable),
	MACHINE_BOOL(ppu.bgTable), MACHINE_BOOL(ppu.showBg), MACHINE_BOOL(ppu.showSprites), MACHINE_BOOL(ppu.showBgLeft),
	MACHINE_BOOL(ppu.showSpritesLeft), MACHINE_BOOL(ppu.gray), MACHINE_BOOL(ppu.emphRed), MACHINE_BOOL(ppu.emphGreen),
	MACHINE_BOOL(ppu.emphBlue), MACHINE_BOOL(ppu.showBgDelayed), MACHINE_BOOL(ppu.showSpritesDelayed),
	MACHINE_BOOL(ppu.showBgInstant), MACHINE_BOOL(ppu.showSpritesInstant), MACHINE_BOOL(ppu.vblank),
	MACHINE_BOOL(ppu.hit), MACHINE_BOOL(ppu.hitDelayed), MACHINE_BOOL(ppu.pendingHit), MACHINE_BOOL(ppu.pendingHit2),
	MACHINE_BOOL(ppu.overflow), MACHINE_BOOL(ppu.overflowDelayed), MACHINE_BOOL(ppu.canHit), MACHINE_BOOL(ppu.vset),
	MACHINE_BOOL(ppu.vsetLatch1), MACHINE_BOOL(ppu.vsetLatch2), MACHINE_BOOL(ppu.pendingVblank),
	MACHINE_BOOL(ppu.read2002), MACHINE_BOOL(ppu.w), MACHINE_BOOL(ppu.ale), MACHINE_BOOL(ppu.copyV),
	MACHINE_BOOL(ppu.wasRendering2001), MACHINE_BOOL(ppu.rd), MACHINE_BOOL(ppu.rdSR), MACHINE_BOOL(ppu.rdL),
	MACHINE_BOOL(ppu.pdRb), MACHINE_BOOL(ppu.readAle), MACHINE_BOOL(ppu.ppuRead), MACHINE_BOOL(ppu.wr),
	MACHINE_BOOL(ppu.wrSR), MACHINE_BOOL(ppu.wrL), MACHINE_BOOL(ppu.dbPar), MACHINE_BOOL(ppu.writeAle),
	MACHINE_BOOL(ppu.tstepLatch), MACHINE_BOOL(ppu.blnkLatch), MACHINE_BOOL(ppu.paletteEnable),
	MACHINE_BOOL(ppu.ppuWrite), MACHINE_BOOL(ppu.commitNt), MACHINE_BOOL(ppu.commitAt), MACHINE_BOOL(ppu.commitLo),
	MACHINE_BOOL(ppu.commitHi), MACHINE_BOOL(ppu.oam2Overflowed), MACHINE_BOOL(ppu.nineObjects),
	MACHINE_BOOL(ppu.oamAddrOverflowed), MACHINE_BOOL(ppu.corruptedOdd), MACHINE_BOOL(ppu.nextHasZero),
	MACHINE_BOOL(ppu.hasZero), MACHINE_BOOL(ppu.corruptOnDisable), MACHINE_BOOL(ppu.corruptOnDisableInstant),
	MACHINE_BOOL(ppu.corruptOnEnable), MACHINE_BOOL(ppu.pendingCorrupt), MACHINE_BOOL(ppu.lineHasSprites),
	MACHINE_BOOL(ppu.lineHasZero), MACHINE_BOOL(ppu.nextZero), MACHINE_BOOL(ppu.spriteFetch), PULSE_BOOLS(0),
	PULSE_BOOLS(1), MACHINE_BOOL(apu.triangle.control), MACHINE_BOOL(apu.triangle.linearReloadFlag),
	MACHINE_BOOL(apu.triangle.enabled), MACHINE_BOOL(apu.noise.lengthHalt), MACHINE_BOOL(apu.noise.constant),
	MACHINE_BOOL(apu.noise.mode), MACHINE_BOOL(apu.noise.envelopeStart), MACHINE_BOOL(apu.noise.enabled),
	MACHINE_BOOL(apu.dmc.levelWritten), MACHINE_BOOL(apu.dmc.irqEnabled), MACHINE_BOOL(apu.dmc.loop),
	MACHINE_BOOL(apu.dmc.active), MACHINE_BOOL(apu.dmc.activeSeen), MACHINE_BOOL(apu.dmc.reading),
	MACHINE_BOOL(apu.dmc.startDue), MACHINE_BOOL(apu.dmc.full), MACHINE_BOOL(apu.dmc.fetched),
	MACHINE_BOOL(apu.dmc.silent), MACHINE_BOOL(apu.dmc.irqFlag),
	MACHINE_BOOL(apu.frame.fiveStep), MACHINE_BOOL(apu.frame.inhibit), MACHINE_BOOL(apu.frame.fiveStepSeen),
	MACHINE_BOOL(apu.frame.flag), MACHINE_BOOL(apu.frame.flagSeen), MACHINE_BOOL(apu.frame.written),
	MACHINE_BOOL(apu.port[0].shiftOwed), MACHINE_BOOL(apu.port[1].shiftOwed), MACHINE_BOOL(apu.strobeWritten),
	MACHINE_BOOL(apu.strobe), MACHINE_BOOL(apu.haltBefore), MACHINE_BOOL(apu.enablesWritten),
	MACHINE_BOOL(apu.mixDirty), MACHINE_BOOL(dma.spriteAsked),
	MACHINE_BOOL(inputState.keyboardColumn), MACHINE_BOOL(inputState.keyboardEnable), MACHINE_BOOL(ppuEveryCycle),
	MACHINE_BOOL(skipPixels), MACHINE_BOOL(busA12Shown), MACHINE_BOOL(prgWritable), MACHINE_BOOL(chrWritable),
	MACHINE_BOOL(watchPpuBus), MACHINE_BOOL(ppuReadHook), MACHINE_BOOL(hasJumper), MACHINE_BOOL(overclockHolding),
	MACHINE_BOOL(frameDone), MACHINE_BOOL(vsRamAccess), MACHINE_BOOL(ram4k), MACHINE_BOOL(internalRom),
	MACHINE_BOOL(cpuFast), MACHINE_BOOL(ram8k),
};

// Whether a state's cartridge is shaped as this run's: one for another, or from a build that sized it
// otherwise, has its RAM and pages laid out for that one
static bool sameShape(const struct Cart* state, const struct Cart* run) {
	uint8_t chrRam;
	memcpy(&chrRam, &state->chrRam, 1);
	return state->prgSize == run->prgSize && state->chrSize == run->chrSize && chrRam == run->chrRam &&
		state->vramSize == run->vramSize && state->wramSize == run->wramSize && state->miscSize == run->miscSize &&
		state->diskSides == run->diskSides && state->diskSideSize == run->diskSideSize && state->mapper == run->mapper &&
		state->submapper == run->submapper;
}

// The machine's own fields in a state, against what it can hold
static bool machineChecked(struct NES* s) {
	stateBools(s, machineBools, sizeof(machineBools) / sizeof(machineBools[0]));
	// The region's clocks are those nesSetRegion() gives it (they divide), or an NTSC VT369's fast
	// mode's, with each phase inside them
	static const int periods[3][2] = { { 12, 4 }, { 16, 5 }, { 15, 5 } };
	int region;
	memcpy(&region, &s->region, sizeof(region));
	if (!within(region, REGION_NTSC, REGION_DENDY) || (s->cpuFast && region != REGION_NTSC) || s->cpuThird > 2 ||
		s->cpuPeriod != (s->cpuFast ? 4 : periods[region][0]) ||
		s->ppuPeriod != periods[region][1] || !within(s->cpuClock, 0, s->cpuPeriod) ||
		!within(s->ppuClock, 0, s->ppuPeriod) || !within(s->ppuCpuClock, 0, s->cpuPeriod - 1)) {
		return false;
	}
	// The PPU's line and dot: they index the picture, and anything past them counts on for ages
	if (!within(s->ppu.scanline, 0, region == REGION_NTSC ? 261 : 311) || !within(s->ppu.dot, 0, 340) ||
		s->ppu.nextCount > 8) {
		return false;
	}
	// What the PPU, the APU and the board are owed, and the overclock's lines: each is caught up or
	// counted down in one go, so one far out of the machine's range (a few frames at most) would stall
	// the run or overflow. The master clocks are as far from overflowing their sums (2^62 clocks is
	// millennia). A Dendy's first dot starts just before power-on, so its clock may be below 0 by less than
	// a dot.
	uint64_t const far = (uint64_t) 1 << 62;
	if (!within(s->ppuLag, -256, 1 << 22) || !within(s->ppuQuietTicks, -(1 << 22), 1 << 22) ||
		!within(s->mapperQuietTicks, -(1 << 22), 1 << 30) || !within(s->quietBudget, -(1 << 16), 1 << 16) ||
		!within(s->apuPending, 0, 1 << 20) || !within(s->apuQuiet, -(1 << 20), 1 << 20) ||
		!within(s->overclockTicks, 0, 1 << 22) || !within(s->overclockRepeat, 0, 1 << 10) || s->masterClock >= far ||
		s->slotTick >= far || s->ppuTick >= far || s->ppu.dotTick + (uint64_t) s->ppuPeriod >= far ||
		s->cpu.cycles >= far || s->apu.cycles >= far || s->audioCycle >= far || (s->audioCycle < s->apu.cycles && s->apu.cycles - s->audioCycle > 1 << 22)) {
		return false;
	}
	// What picks from a table or shifts, to the bits the hardware has
	s->cpu.opcodeSwap &= OPCODE_SWAP_OFF | OPCODE_SWAP_OTHER | OPCODE_SWAP_KIND;
	s->ppu.fineX &= 7;
	s->ppu.vramReadAddress &= 0x3FFF;
	s->ppu.vramWriteAddress &= 0x3FFF;
	s->ppu.parNt &= 0x3FFF;
	s->ppu.parAt &= 0x3FFF;
	s->ppu.parChr &= 0x3FFF;
	apuChecked(s);
	// Hooks only for a board that has them; a DualSystem's shared RAM is read through its own
	if (!s->board->read) {
		s->readHooks &= s->vsShared ? 0xC0 : 0;
	}
	// The CPU RAM past 2 KB only for a cartridge with the work RAM that holds it
	s->ram4k &= s->cart.wramSize >= 0x2800;
	s->internalRom &= s->cart.wramSize >= 0x4000;
	s->ram8k &= s->cart.wramSize >= 0x4000;
	s->ppuReadHook &= s->board->ppuRead != NULL;
	s->watchPpuBus &= s->board->ppuBus != NULL;
	s->ppuEveryCycle = s->board->m2Rise != NULL;
	return true;
}

// The state checked as the machine it would make (in checked), with its board's extra state (in
// *extra), or false to refuse it
static bool stateChecked(struct NES* nes, const uint8_t* in, size_t size, const uint8_t** extra) {
	struct StateHeader header;
	size_t const need = nesStateSize(nes);
	if (size < need && (size < need - genieSize(nes) || geniePresent())) {
		return false;
	}
	memcpy(&header, in, sizeof(header));
	if (header.magic != STATE_MAGIC || header.version != STATE_VERSION || header.size != sizeof(struct NES) ||
		header.prgCrc != nes->cart.prgCrc) {
		return false;
	}
	in += sizeof(header);
	struct NES* s = &checked;
	copyMachine(s, in);
	if (!sameShape(&s->cart, &nes->cart)) {
		return false;
	}
	// What belongs to this run rather than to the state: the cartridge but for its four-screen RAM,
	// pointers, the frontend's settings and buttons, cheats and mixer
	static struct Cart cart;
	cart = nes->cart;
	memcpy(cart.extraNt, s->cart.extraNt, sizeof(cart.extraNt));
	s->cart = cart;
	s->board = nes->board;
	s->frameBuffer = nes->frameBuffer;
	s->dual = nes->dual;
	s->vsShared = nes->vsShared;
	s->vsSub = nes->vsSub;
	s->audioOut = nes->audioOut;
	s->audioCapacity = nes->audioCapacity;
	s->audioCount = 0;
	s->sampleRate = nes->sampleRate;
	s->exactPpu = nes->exactPpu;
	s->dotPpu = nes->dotPpu;
	s->exactTiming = nes->exactTiming;
	s->pads[0] = nes->pads[0];
	s->pads[1] = nes->pads[1];
	s->fdsBios = nes->fdsBios;
	s->jumper = nes->jumper;
	s->powerRam = nes->powerRam;
	s->emulatorRules = nes->emulatorRules;
	s->diskByHand = nes->diskByHand;
	s->powerClock = nes->powerClock;
	s->consoleSound = nes->consoleSound;
	memcpy(s->cheats, nes->cheats, sizeof(s->cheats));
	s->cheatCount = nes->cheatCount;
	s->input = nes->input;
	s->cheatPages = nes->cheatPages;
	s->overclockLines = nes->overclockLines;
	s->overclockPostRender = nes->overclockPostRender;
	s->noSpriteLimit = nes->noSpriteLimit;
	s->mixer = nes->mixer;
	s->apu.stereo = nes->mixer.custom;
	if (!machineChecked(s)) {
		return false;
	}
	// The pages, as whole pages of this run's buffers (in the machine the state goes into)
	uint32_t tags[32];
	memcpy(tags, in + sizeof(struct NES), sizeof(tags));
	for (int i = 0; i < 16; i++) {
		if (!decode(nes, tags[i], 0x1000, &s->prgPages[i]) || !decode(nes, tags[16 + i], 0x400, &s->chrPages[i])) {
			return false;
		}
	}
	*extra = in + sizeof(struct NES) + sizeof(tags) + wramSize(nes) + (nes->cart.chrRam ? nes->cart.chrSize : 0) +
		nes->cart.vramSize;
	return !nes->board->loaded || nes->board->loaded(s, nes->board->saveExtra ? *extra : NULL);
}

bool nesStateCheck(struct NES* nes, const void* data, size_t size) {
	const uint8_t* extra;
	return stateChecked(nes, data, size, &extra);
}

bool nesLoadState(struct NES* nes, const void* data, size_t size) {
	const uint8_t* extra;
	if (!stateChecked(nes, data, size, &extra)) {
		return false;
	}
	size_t const need = nesStateSize(nes), extraBytes = extraSize(nes);
	struct AudioOut audio;
	audioOutGet(nes, &audio);
	// The run's changes not yet turned into samples are of its own time, not the state's
	audio.changeCount = 0;
	copyMachine(nes, &checked);
	// The sound saved with it this run, newest first, or settled on the state's
	unsigned const saved = sizeof(savedAudio) / sizeof(savedAudio[0]);
	bool found = false;
	for (unsigned i = 0; i < saved && i < savedAudioCount; i++) {
		unsigned const slot = (savedAudioCount - 1 - i) % saved;
		if (savedAudio[slot].nes == nes && savedAudio[slot].clock == nes->masterClock) {
			audio = savedAudio[slot].out;
			found = true;
			break;
		}
	}
	audioOutPut(nes, &audio);
	if (!found) {
		apuSettleAudio(nes);
	}
	// The board ran every cycle before the state was saved; what it may skip is worked out again
	nes->boardPending = 0;
	nes->boardQuiet = nes->board->cpuCycles ? 0 : 0xFFFF;
	// As this build works it out, whatever the build that saved it did (an older one stepped the
	// Disk System's every cycle)
	nes->slowCycles = nes->ppuEveryCycle || nes->board->cpuCycle || nes->exactTiming || nes->cpuFast;
	nes->quietGranted = nes->quietBudget;
	nes->busShown = false;
	const uint8_t* in = (const uint8_t*) data + sizeof(struct StateHeader) + sizeof(struct NES) + 32 * sizeof(uint32_t);
	memcpy(nes->cart.wram, in, wramSize(nes));
	in += wramSize(nes);
	if (nes->cart.chrRam) {
		memcpy(nes->cart.chr, in, nes->cart.chrSize);
		in += nes->cart.chrSize;
	}
	if (nes->cart.vram) {
		memcpy(nes->cart.vram, in, nes->cart.vramSize);
		in += nes->cart.vramSize;
	}
	if (nes->board->loadExtra) {
		nes->board->loadExtra(nes, in);
	}
	in += extraBytes;
	parLoadState(nes, in);
	in += parStateSize();
	if (size >= need && genieSize(nes)) {
		genieLoadState(nes, in);
	}
	return true;
}

// A DualSystem's two states, each checked before either is taken, and the boards no further apart than
// they run (the second board catches up to the main one's cycle a step at a time)
bool nesLoadStateDual(struct NES* nes, struct NES* sub, const void* data, size_t first, size_t second) {
	const uint8_t* const at = data;
	if (!nesStateCheck(nes, at, first)) {
		return false;
	}
	uint64_t const mainCycles = checked.cpu.cycles;
	if (!nesStateCheck(sub, at + first, second)) {
		return false;
	}
	uint64_t const subCycles = checked.cpu.cycles;
	if ((mainCycles > subCycles ? mainCycles - subCycles : subCycles - mainCycles) > 1 << 16) {
		return false;
	}
	return nesLoadState(nes, at, first) && nesLoadState(sub, at + first, second);
}
