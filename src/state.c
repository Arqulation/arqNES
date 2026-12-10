/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"
#include "par.h"
#include "genie.h"

#include <stddef.h>
#include <string.h>

// Save states: the machine as it is in memory, with the bank pointers written as which buffer and
// where in it, then the cartridge's work RAM and CHR RAM.

enum { STATE_MAGIC = 0x53454E41, STATE_VERSION = 1 };

struct StateHeader {
	uint32_t magic, version, size, prgCrc;
};

enum Buffer { BUF_NONE, BUF_PRG, BUF_CHR, BUF_WRAM, BUF_NT, BUF_EXTRA_NT, BUF_RAM, BUF_VRAM };

static uint32_t encode(struct NES* nes, const uint8_t* p) {
	struct {
		const uint8_t* base;
		uint32_t size;
	} buffers[] = {
		{ NULL, 0 },
		{ nes->cart.prg, nes->cart.prgSize },
		{ nes->cart.chr, nes->cart.chrSize },
		{ nes->cart.wram, nes->cart.wramSize ? nes->cart.wramSize : 0x2000 },
		{ nes->ppu.ntRam, sizeof(nes->ppu.ntRam) },
		{ nes->cart.extraNt, sizeof(nes->cart.extraNt) },
		{ nes->ram, sizeof(nes->ram) },
		{ nes->cart.vram, nes->cart.vramSize },
	};
	if (!p) {
		return 0;
	}
	for (int i = 1; i < (int) (sizeof(buffers) / sizeof(buffers[0])); i++) {
		if (buffers[i].base && p >= buffers[i].base && p < buffers[i].base + buffers[i].size) {
			return (uint32_t) i << 24 | (uint32_t) (p - buffers[i].base);
		}
	}
	return 0;
}

static uint8_t* decode(struct NES* nes, uint32_t tag) {
	uint32_t offset = tag & 0xFFFFFF;
	switch (tag >> 24) {
	case BUF_PRG:
		return nes->cart.prg + offset;
	case BUF_CHR:
		return nes->cart.chr + offset;
	case BUF_WRAM:
		return nes->cart.wram + offset;
	case BUF_NT:
		return nes->ppu.ntRam + offset;
	case BUF_EXTRA_NT:
		return nes->cart.extraNt + offset;
	case BUF_RAM:
		return nes->ram + offset;
	case BUF_VRAM:
		return nes->cart.vram + offset;
	default:
		return NULL;
	}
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

bool nesLoadState(struct NES* nes, const void* data, size_t size) {
	const uint8_t* in = data;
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
	// What belongs to this run rather than to the state
	struct Cart cart = nes->cart;
	const struct Board* board = nes->board;
	uint16_t* frameBuffer = nes->frameBuffer;
	struct NES* dual = nes->dual;
	uint8_t* vsShared = nes->vsShared;
	bool vsSub = nes->vsSub;
	int16_t* audioOut = nes->audioOut;
	uint64_t audioCapacity = nes->audioCapacity;
	int sampleRate = nes->sampleRate;
	bool exactPpu = nes->exactPpu, exactTiming = nes->exactTiming, dotPpu = nes->dotPpu;
	uint8_t pads[2] = { nes->pads[0], nes->pads[1] };
	const uint8_t* fdsBios = nes->fdsBios;
	int jumper = nes->jumper;
	struct Cheat cheats[MAX_CHEATS];
	int cheatCount = nes->cheatCount;
	struct InputConfig input = nes->input;
	uint16_t cheatPages = nes->cheatPages;
	memcpy(cheats, nes->cheats, sizeof(cheats));
	int overclockLines = nes->overclockLines;
	bool overclockPostRender = nes->overclockPostRender, noSpriteLimit = nes->noSpriteLimit;
	struct Mixer mixer = nes->mixer;
	struct AudioOut audio;
	audioOutGet(nes, &audio);
	// The run's changes not yet turned into samples are of its own time, not the state's
	audio.changeCount = 0;

	memcpy(nes, in, sizeof(struct NES));
	in += sizeof(struct NES);
	nes->cart.prg = cart.prg;
	nes->cart.chr = cart.chr;
	nes->cart.wram = cart.wram;
	nes->cart.vram = cart.vram;
	nes->cart.misc = cart.misc;
	nes->cart.disk = cart.disk;
	nes->board = board;
	nes->frameBuffer = frameBuffer;
	nes->dual = dual;
	nes->vsShared = vsShared;
	nes->vsSub = vsSub;
	nes->audioOut = audioOut;
	nes->audioCapacity = audioCapacity;
	nes->sampleRate = sampleRate;
	nes->exactPpu = exactPpu;
	nes->dotPpu = dotPpu;
	nes->exactTiming = exactTiming;
	nes->pads[0] = pads[0];
	nes->pads[1] = pads[1];
	nes->fdsBios = fdsBios;
	nes->jumper = jumper;
	memcpy(nes->cheats, cheats, sizeof(cheats));
	nes->cheatCount = cheatCount;
	nes->input = input;
	nes->cheatPages = cheatPages;
	nes->overclockLines = overclockLines;
	nes->overclockPostRender = overclockPostRender;
	nes->noSpriteLimit = noSpriteLimit;
	nes->mixer = mixer;
	nes->apu.stereo = mixer.custom;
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
	nes->boardQuiet = board->cpuCycles ? 0 : 0xFFFF;
	// As this build works it out, whatever the build that saved it did (an older one stepped the
	// Disk System's every cycle)
	nes->slowCycles = nes->ppuEveryCycle || board->cpuCycle || nes->exactTiming;
	nes->quietGranted = nes->quietBudget;
	nes->busShown = false;
	uint32_t tags[32];
	memcpy(tags, in, sizeof(tags));
	in += sizeof(tags);
	for (int i = 0; i < 16; i++) {
		nes->prgPages[i] = decode(nes, tags[i]);
		nes->chrPages[i] = decode(nes, tags[16 + i]);
	}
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
		in += extraSize(nes);
	}
	parLoadState(nes, in);
	in += parStateSize();
	if (size >= need && genieSize(nes)) {
		genieLoadState(nes, in);
	}
	return true;
}
