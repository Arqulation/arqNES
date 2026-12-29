/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

// The Famicom Disk System: the RAM adapter's 32 KB of RAM at $6000-$DFFF, the BIOS at $E000, 8 KB
// of CHR RAM, a timer IRQ, the disk drive and the wavetable sound. Disks are kept as the drive
// sees them, a byte every 149 CPU cycles: a long gap, then each block as a start mark, its data and
// CRC, and a short gap.

enum {
	FDS_SIDE_BYTES = 65500,
	LEAD_GAP = 3537,
	BLOCK_GAP = 122,
	BYTE_CYCLES = 150,
	// From the motor starting (or the head returning) to the start of the disk
	SPIN_UP = 50000,
};

struct Fds {
	uint16_t timerReload, timerCounter;
	bool timerRepeat, timerEnabled, timerIrq, diskIrq;
	bool diskEnabled, soundEnabled;
	uint8_t control, writeData, readData, external;
	bool transferred, endOfHead, scanning, gapEnded;
	int side;
	uint32_t position;
	int32_t delay;
	uint16_t crc;
	struct FdsSound sound;
	// Changing sides for a game that waits for the disk to come out (waitForSide())
	uint32_t waitStart, waitRead, padAt, stillStart, lookedAt, looks;
	bool changing, noSuchSide, bounce, biosWaits;
	uint8_t changes, returns, before, asks;
};

#define FD STATE(Fds)

static void updateIrq(struct NES* nes) {
	nesSetIrq(nes, IRQ_MAPPER, FD->timerIrq || FD->diskIrq);
}

static uint8_t* sideData(struct NES* nes) {
	return FD->side >= 0 ? nes->cart.disk + FD->side * nes->cart.diskSideSize : NULL;
}

// CRC-16 as the drive adds it, low bit first
static uint16_t crcByte(uint16_t crc, uint8_t value) {
	for (int i = 0; i < 8; i++) {
		bool bit = (crc ^ (value >> i)) & 1;
		crc = (crc >> 1) ^ (bit ? 0x8408 : 0);
	}
	return crc;
}

// The drive: one byte under the head every BYTE_CYCLES while the motor runs
static void driveCycle(struct NES* nes) {
	struct Fds* f = FD;
	uint8_t* disk = sideData(nes);
	if (!disk || !(f->control & 0x01)) {
		f->endOfHead = true;
		f->scanning = false;
		return;
	}
	if ((f->control & 0x02) && !f->scanning) {
		return;
	}
	if (f->endOfHead) {
		f->endOfHead = false;
		f->delay = SPIN_UP;
		f->position = 0;
		f->gapEnded = false;
		return;
	}
	if (--f->delay > 0) {
		return;
	}
	f->scanning = true;
	bool started = f->control & 0x40;
	bool irq = f->control & 0x80;
	uint8_t value;
	if (f->control & 0x04) {
		value = disk[f->position];
		if (!started) {
			f->gapEnded = false;
			f->crc = 0;
		} else if (!f->gapEnded) {
			// The start mark ends the gap; data follows it
			if (value) {
				f->gapEnded = true;
				f->crc = crcByte(0, value);
			}
		} else {
			if (!(f->control & 0x10)) {
				f->crc = crcByte(f->crc, value);
			}
			f->readData = value;
			f->transferred = true;
			if (irq) {
				f->diskIrq = true;
				updateIrq(nes);
			}
		}
	} else {
		value = 0;
		if (!started) {
			f->crc = 0;
		} else {
			if (f->control & 0x10) {
				value = f->crc & 0xFF;
				f->crc >>= 8;
			} else {
				value = f->writeData;
				f->crc = crcByte(f->crc, value);
				f->transferred = true;
				if (irq) {
					f->diskIrq = true;
					updateIrq(nes);
				}
			}
		}
		disk[f->position] = value;
		f->gapEnded = false;
	}
	if (++f->position >= nes->cart.diskSideSize) {
		f->endOfHead = true;
		f->scanning = false;
		f->control &= ~0x01;
	} else {
		f->delay = BYTE_CYCLES;
	}
}

// Sound

static void envelopeTick(uint8_t* gain, bool increase) {
	if (increase && *gain < 32) {
		(*gain)++;
	} else if (!increase && *gain > 0) {
		(*gain)--;
	}
}

// The wave's step each CPU cycle: the pitch times the mod counter's factor, NESdev's formula (FDS audio,
// Modulation unit), always in effect. The factor is 64 for no modulation, so the wave position is the
// accumulator's bits 22-27 (bits 18-23 of the hardware's, which adds this every 16 cycles).
static uint32_t modulatedPitch(const struct FdsSound* s) {
	int temp = s->modCounter * s->modGain;
	// Rounded up only while positive, bit 4 aside
	if ((temp & 0x0F) && !(temp & 0x800)) {
		temp += 0x20;
	}
	// Four bits dropped, centred on $40
	temp = ((temp + 0x400) >> 4) & 0xFF;
	return ((uint32_t) s->pitch * (uint32_t) temp) & 0xFFFFF;
}

void fdsSoundCycle(struct FdsSound* s) {
	if (!s->envelopeHalt && !s->waveHalt && s->masterSpeed) {
		if (!s->volumeDirect && --s->volumeTimer <= 0) {
			s->volumeTimer = 8 * (s->volumeSpeed + 1) * s->masterSpeed;
			envelopeTick(&s->volume, s->volumeIncrease);
		}
		if (!s->modDirect && --s->modTimer <= 0) {
			s->modTimer = 8 * (s->modSpeed + 1) * s->masterSpeed;
			envelopeTick(&s->modGain, s->modIncrease);
		}
	}
	if (!s->modHalt && s->modPitch) {
		s->modPhase += s->modPitch;
		if (s->modPhase >= 0x10000) {
			s->modPhase -= 0x10000;
			static const int8_t steps[8] = { 0, 1, 2, 4, 0, -4, -2, -1 };
			uint8_t step = s->modTable[s->modPosition];
			s->modPosition = (s->modPosition + 1) & 63;
			s->modCounter = step == 4 ? 0 : (int8_t) ((uint8_t) ((s->modCounter + steps[step]) << 1)) >> 1;
		}
	}
	if (!s->waveHalt) {
		s->wavePhase = (s->wavePhase + modulatedPitch(s)) & 0x0FFFFFFF;
	}
	if (!s->waveWrite) {
		s->waveOutput = s->wave[s->wavePhase >> 22];
	}
	// About 2.4 times a square at full volume, through the adapter's low-pass at about 2 kHz
	static const int32_t master[4] = { 1815, 1210, 908, 726 };
	int32_t level = (s->waveOutput * (s->volume < 32 ? s->volume : 32) * master[s->masterVolume]) >> 8;
	s->filtered += ((level - s->filtered) * 460) >> 16;
}

static int32_t within(int32_t value, int32_t low, int32_t high) {
	return value < low ? low : value > high ? high : value;
}

void fdsSoundLoaded(struct FdsSound* s) {
	static const struct StateBool bools[] = {
		STATE_BOOL(struct FdsSound, volumeIncrease), STATE_BOOL(struct FdsSound, volumeDirect),
		STATE_BOOL(struct FdsSound, modIncrease), STATE_BOOL(struct FdsSound, modDirect),
		STATE_BOOL(struct FdsSound, waveHalt), STATE_BOOL(struct FdsSound, envelopeHalt),
		STATE_BOOL(struct FdsSound, modHalt), STATE_BOOL(struct FdsSound, waveWrite),
	};
	stateBools(s, bools, sizeof(bools) / sizeof(bools[0]));
	// Each field within the bits fdsSoundWrite() gives it, and the wave's and mod table's positions
	// within them
	for (int i = 0; i < 64; i++) {
		s->wave[i] &= 0x3F;
		s->modTable[i] &= 7;
	}
	s->waveOutput &= 0x3F;
	s->volumeSpeed &= 0x3F;
	s->modSpeed &= 0x3F;
	s->masterVolume &= 3;
	s->wavePhase &= 0x0FFFFFFF;
	s->modPosition &= 63;
	// The envelope timers as far as 8 * (speed + 1) * master speed sets them, the filter between
	// silence and the loudest level fdsSoundCycle() makes (a wave step of 63 at volume 32, master 1815)
	s->volumeTimer = within(s->volumeTimer, 0, 8 * 64 * 255);
	s->modTimer = within(s->modTimer, 0, 8 * 64 * 255);
	s->filtered = within(s->filtered, 0, 63 * 32 * 1815 >> 8);
}

void fdsSoundReset(struct FdsSound* s) {
	memset(s, 0, sizeof(*s));
	s->masterSpeed = 0xE8;
	s->waveHalt = s->modHalt = true;
}

// $4040-$4092
uint8_t fdsSoundRead(const struct FdsSound* s, uint16_t address, uint8_t open) {
	if (address >= 0x4040 && address < 0x4080) {
		return (open & 0xC0) | (s->waveWrite ? s->wave[address & 0x3F] : s->waveOutput);
	}
	if (address == 0x4090) {
		return (open & 0xC0) | s->volume;
	}
	if (address == 0x4092) {
		return (open & 0xC0) | s->modGain;
	}
	return open;
}

void fdsSoundWrite(struct FdsSound* s, uint16_t address, uint8_t value) {
	if (address < 0x4080) {
		if (s->waveWrite) {
			s->wave[address & 0x3F] = value & 0x3F;
		}
		return;
	}
	switch (address) {
	case 0x4080:
		s->volumeDirect = value & 0x80;
		s->volumeIncrease = value & 0x40;
		s->volumeSpeed = value & 0x3F;
		if (s->volumeDirect) {
			s->volume = value & 0x3F;
		}
		s->volumeTimer = 8 * (s->volumeSpeed + 1) * s->masterSpeed;
		break;
	case 0x4082:
		s->pitch = (s->pitch & 0xF00) | value;
		break;
	case 0x4083:
		s->pitch = (s->pitch & 0xFF) | (value & 0x0F) << 8;
		s->waveHalt = value & 0x80;
		s->envelopeHalt = value & 0x40;
		if (s->waveHalt) {
			s->wavePhase = 0;
		}
		break;
	case 0x4084:
		s->modDirect = value & 0x80;
		s->modIncrease = value & 0x40;
		s->modSpeed = value & 0x3F;
		if (s->modDirect) {
			s->modGain = value & 0x3F;
		}
		s->modTimer = 8 * (s->modSpeed + 1) * s->masterSpeed;
		break;
	case 0x4085:
		s->modCounter = (int8_t) (value << 1) >> 1;
		break;
	case 0x4086:
		s->modPitch = (s->modPitch & 0xF00) | value;
		break;
	case 0x4087:
		s->modPitch = (s->modPitch & 0xFF) | (value & 0x0F) << 8;
		s->modHalt = value & 0x80;
		if (s->modHalt) {
			s->modPhase = 0;
		}
		break;
	case 0x4088:
		if (s->modHalt) {
			s->modTable[s->modPosition] = s->modTable[(s->modPosition + 1) & 63] = value & 7;
			s->modPosition = (s->modPosition + 2) & 63;
		}
		break;
	case 0x4089:
		s->waveWrite = value & 0x80;
		s->masterVolume = value & 3;
		break;
	case 0x408A:
		s->masterSpeed = value;
		break;
	}
}

static bool headerMatches(struct NES* nes, int side, const uint8_t* want) {
	const uint8_t* header = nes->cart.disk + side * nes->cart.diskSideSize + LEAD_GAP + 1 + 15;
	for (int i = 0; i < 10; i++) {
		if (want[i] != 0xFF && want[i] != header[i]) {
			return false;
		}
	}
	return true;
}

// Picks the side the BIOS is about to check for: CheckDiskHeader ($E445) compares the disk's header
// with 10 bytes at ($00), $FF matching anything. It's caught at its first $4025 write, in $E685 by
// way of $E6E3 and $E64D (their return addresses on the stack), before the drive starts: watching
// the BIOS's own page for the $E445 fetch would take every BIOS read off the CPU's fast path.
static bool inCheckDiskHeader(const struct NES* nes) {
	static const uint8_t returns[6] = { 0x4F, 0xE6, 0xE5, 0xE6, 0x47, 0xE4 };
	for (int i = 0; i < 6; i++) {
		if (nes->ram[0x100 + ((nes->cpu.s + 1 + i) & 0xFF)] != returns[i]) {
			return false;
		}
	}
	return true;
}

static void autoInsert(struct NES* nes) {
	struct Fds* f = FD;
	const uint8_t* want = NULL;
	uint16_t pointer = nes->ram[0] | nes->ram[1] << 8;
	uint8_t id[10];
	for (int i = 0; i < 10; i++) {
		uint16_t a = pointer + i;
		uint8_t* page = a >= 0x6000 ? nes->prgPages[a >> 12] : NULL;
		id[i] = a < 0x2000 ? nes->ram[a & 0x7FF] : page ? page[a & 0xFFF] : 0xFF;
	}
	want = id;
	f->noSuchSide = false;
	if (f->side >= 0 && headerMatches(nes, f->side, want)) {
		return;
	}
	for (int side = 0; side < nes->cart.diskSides; side++) {
		if (headerMatches(nes, side, want)) {
			// Back to the side it had before a change: the disk it's after isn't here
			f->returns = f->changes && side == f->before ? f->returns + (f->returns < 2) : 0;
			f->side = side;
			f->endOfHead = true;
			f->scanning = false;
			f->changing = false;
			return;
		}
	}
	f->noSuchSide = true;
}

static void changeSide(struct NES* nes, int side) {
	FD->side = side;
	FD->endOfHead = true;
	FD->scanning = false;
	nes->boardQuiet = 0;
}

// A game reading the controllers (their strobe)
static void fdsOut(struct NES* nes, uint8_t value) {
	if (value & 1) {
		FD->padAt = (uint32_t) nes->cpu.cycles;
	}
}

// The background as it stands: the nametables and the scroll
static uint32_t background(const struct NES* nes) {
	uint32_t h = (uint32_t) nes->ppu.t << 3 | nes->ppu.fineX;
	for (size_t i = 0; i < sizeof(nes->ppu.ntRam); i++) {
		h = (h ^ nes->ppu.ntRam[i]) * 16777619;
	}
	return h;
}

// Many games check a header only once they've seen the disk taken out, which is up to the player. One
// that asks for the drive's status frame after frame for a second, with the motor off and the controllers
// not read, is waiting for that: the disk comes out, and the next side goes in a second later. If that's
// another side than the game's after, autoInsert() turns to it. A game still waiting sees it again every
// 5 seconds, its message perhaps only now finished. Some ask as they're played, and pause with the disk
// out, so one that reads the controllers must leave the background still for 3 seconds (then 5), or do
// nothing but ask, over and over, for as long, and sees it three times a load at most. From the second
// time the drive's switch bounces as the disk goes in: one game only takes it when it goes in between two
// of its reads. A load the game starts with the disk out finds it in. Not when the side it wants isn't
// here. False as the switch bounces.
static bool waitForSide(struct NES* nes) {
	struct Fds* f = FD;
	uint32_t const now = (uint32_t) nes->cpu.cycles, second = (uint32_t) clockRateOf(nes);
	bool const bios = nes->cpu.pc >= 0xE000;
	// By hand, only a change already under way is finished
	if (nes->diskByHand && !f->changing && !f->bounce) {
		return true;
	}
	if (f->side < 0) {
		bool const load = bios && !f->biosWaits;
		if (f->changing && (load || now - f->waitStart > second)) {
			changeSide(nes, (f->before + 1) % nes->cart.diskSides);
			f->changing = false;
			f->bounce = f->changes > 1 && !load;
			f->waitStart = f->waitRead = now;
		}
		return true;
	}
	if (f->bounce) {
		f->bounce = false;
		f->waitRead = now;
		return false;
	}
	if ((f->control & 1) || f->noSuchSide || f->returns >= 2 || now - f->waitRead > second / 20) {
		f->waitStart = f->stillStart = now;
	}
	f->waitRead = now;
	f->asks += f->asks < 255;
	if (now - f->lookedAt > second / 70) {
		uint32_t const looks = background(nes);
		f->lookedAt = now;
		// The asks beyond 32 each time this looks, up to 255: only an unbroken run of them adds up
		f->asks = f->asks > 32 ? f->asks - 32 : 0;
		if (looks != f->looks) {
			f->looks = looks;
			f->stillStart = f->asks > 128 ? f->stillStart : now;
		}
	}
	bool const still = now - f->stillStart > (f->changes ? 5 : 3) * second && f->changes < 3;
	if (now - f->waitStart > (f->changes ? 5 : 1) * second && (now - f->padAt > second || still)) {
		// A game that waits on takes the side it was given first
		if (!f->changes) {
			f->before = (uint8_t) f->side;
		}
		changeSide(nes, -1);
		f->changing = true;
		f->changes += f->changes < 3;
		f->biosWaits = bios;
		f->waitStart = now;
	}
	return true;
}

static uint8_t fdsRead(struct NES* nes, uint16_t address) {
	struct Fds* f = FD;
	uint8_t open = nes->cpu.openBus;
	if (address >= 0xE000) {
		return nes->cart.prg[address - 0xE000];
	}
	// The drive, timer and sound as they are at this access
	nesBoardSync(nes);
	if (f->diskEnabled) {
		switch (address) {
		case 0x4030: {
			uint8_t value = (open & 0x24) | f->timerIrq | f->transferred << 1 | (f->control & 0x08) |
				f->endOfHead << 6 | 0x80;
			f->timerIrq = f->diskIrq = f->transferred = false;
			updateIrq(nes);
			return value;
		}
		case 0x4031:
			f->transferred = false;
			f->diskIrq = false;
			updateIrq(nes);
			return f->readData;
		case 0x4032: {
			bool const steady = nes->cart.diskSides < 2 || waitForSide(nes);
			bool inserted = steady && f->side >= 0;
			bool ready = inserted && f->scanning;
			return (open & 0xF8) | !inserted | !ready << 1 | !inserted << 2;
		}
		case 0x4033:
			return (f->external & 0x7F) | 0x80;
		}
	}
	return fdsSoundRead(&f->sound, address, open);
}

static void fdsWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct Fds* f = FD;
	if (address >= 0x6000) {
		return;
	}
	// The drive, timer and sound as they are at this write, which may start something: their quiet
	// stretch is worked out again after it
	nesBoardWriteSync(nes);
	if (address == 0x4023) {
		f->diskEnabled = value & 1;
		f->soundEnabled = value & 2;
		if (!f->soundEnabled) {
			// The volume envelope as if $4080 were $80 (direct, no volume) until it's written again
			f->sound.volumeDirect = true;
			f->sound.volumeIncrease = false;
			f->sound.volumeSpeed = 0;
		}
		if (!f->diskEnabled) {
			f->timerEnabled = false;
			f->timerIrq = f->diskIrq = false;
			updateIrq(nes);
		}
		return;
	}
	if (address >= 0x4040 && address <= 0x408A) {
		// With the sound off ($4023 bit 1), the volume envelope, mod counter and mod table stay as the
		// reset leaves them; the rest can still be written (NESdev, FDS audio: Audio reset)
		if (f->soundEnabled || (address != 0x4080 && address != 0x4085 && address != 0x4088)) {
			fdsSoundWrite(&f->sound, address, value);
		}
		return;
	}
	if (!f->diskEnabled) {
		return;
	}
	switch (address) {
	case 0x4020:
		f->timerReload = (f->timerReload & 0xFF00) | value;
		break;
	case 0x4021:
		f->timerReload = (f->timerReload & 0x00FF) | value << 8;
		break;
	case 0x4022:
		f->timerRepeat = value & 1;
		f->timerEnabled = value & 2;
		if (f->timerEnabled) {
			f->timerCounter = f->timerReload;
		}
		f->timerIrq = false;
		updateIrq(nes);
		break;
	case 0x4024:
		f->writeData = value;
		f->transferred = false;
		f->diskIrq = false;
		updateIrq(nes);
		break;
	case 0x4025:
		if (nes->cart.diskSides > 1 && !nes->diskByHand && inCheckDiskHeader(nes)) {
			autoInsert(nes);
		}
		if (value & ~f->control & 1) {
			f->changes = 0;
		}
		f->control = value;
		f->diskIrq = false;
		updateIrq(nes);
		nesSetMirroring(nes, (value & 0x08) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
		break;
	case 0x4026:
		f->external = value;
		break;
	}
}

// The sound's level each cycle the board has run and the mix hasn't taken yet: levels[head..head+count),
// the first for APU cycle first. Not in the state: at the end of each frame the mix has taken them all.
enum { FDS_LEVELS = 1 << 16 };
static struct {
	int32_t levels[FDS_LEVELS];
	uint32_t head, count;
	uint64_t first;
} pending;

static void fdsCycles(struct NES* nes, int cycles) {
	struct Fds* f = FD;
	// These cycles' APU cycle numbers: the APU's count and the board's run together
	uint64_t const start = nes->apu.cycles + (uint64_t) nes->apuPending - (uint64_t) cycles + 1;
	if (!pending.count || pending.first + pending.count != start) {
		pending.head = pending.count = 0;
		pending.first = start;
	}
	if (pending.head + pending.count + (uint32_t) cycles > FDS_LEVELS) {
		memmove(pending.levels, pending.levels + pending.head, pending.count * sizeof(*pending.levels));
		pending.head = 0;
		if (pending.count + (uint32_t) cycles > FDS_LEVELS) {
			// Nothing has taken them for longer than a frame: the oldest go
			uint32_t drop = pending.count + (uint32_t) cycles - FDS_LEVELS;
			drop = drop < pending.count ? drop : pending.count;
			memmove(pending.levels, pending.levels + drop, (pending.count - drop) * sizeof(*pending.levels));
			pending.count -= drop;
			pending.first += drop;
		}
	}
	int32_t* out = pending.levels + pending.head + pending.count;
	for (int i = 0; i < cycles; i++) {
		if (f->timerEnabled && f->diskEnabled) {
			if (f->timerCounter == 0) {
				f->timerIrq = true;
				updateIrq(nes);
				f->timerCounter = f->timerReload;
				if (!f->timerRepeat) {
					f->timerEnabled = false;
				}
			} else {
				f->timerCounter--;
			}
		}
		driveCycle(nes);
		if (!f->soundEnabled) {
			// The sound held in reset: no volume, the wave at its start, the mod counter at 0
			f->sound.volume = 0;
			f->sound.wavePhase = 0;
			f->sound.modCounter = 0;
		}
		fdsSoundCycle(&f->sound);
		*out++ = f->sound.filtered;
		pending.count++;
	}
}

// Cycles that can pass before the timer or the drive can raise the IRQ (or the drive move on)
static int fdsQuiet(struct NES* nes) {
	struct Fds* f = FD;
	int quiet = 0xFFFE;
	if (f->timerEnabled && f->diskEnabled) {
		quiet = f->timerCounter < quiet ? f->timerCounter : quiet;
	}
	if (sideData(nes) && (f->control & 0x01) && !((f->control & 0x02) && !f->scanning)) {
		int drive = f->endOfHead ? SPIN_UP : f->delay - 1;
		quiet = drive < quiet ? drive : quiet;
	}
	return quiet < 0 ? 0 : quiet;
}

static int32_t fdsAudioSum(struct NES* nes, uint64_t first, uint64_t last, float sides[2]) {
	(void) nes;
	int32_t sum = 0;
	while (pending.count && pending.first <= last) {
		if (pending.first >= first) {
			sum += pending.levels[pending.head];
		}
		pending.head++;
		pending.count--;
		pending.first++;
	}
	if (!pending.count) {
		pending.head = 0;
	}
	sides[0] = sides[1] = (float) sum;
	return sum;
}

static void fdsSync(struct NES* nes) {
	nesMapWram(nes, 0x6000, 0x8000, 0, true);
	nesMapPrg(nes, 0xE000, 0x2000, 0);
	nesMapChr(nes, 0, 0x2000, 0);
	nesSetMirroring(nes, (FD->control & 0x08) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
	nes->readHooks = 1 << 4;
}

static void fdsReset(struct NES* nes, bool hard) {
	struct Fds* f = FD;
	if (hard) {
		memset(f, 0, sizeof(*f));
		f->side = nes->cart.diskSides ? 0 : -1;
		f->endOfHead = true;
		fdsSoundReset(&f->sound);
	}
	fdsSync(nes);
}

static size_t fdsSaveExtra(struct NES* nes, uint8_t* out) {
	size_t size = (size_t) nes->cart.diskSides * nes->cart.diskSideSize;
	if (out) {
		memcpy(out, nes->cart.disk, size);
	}
	return size;
}

static void fdsLoadExtra(struct NES* nes, const uint8_t* in) {
	memcpy(nes->cart.disk, in, (size_t) nes->cart.diskSides * nes->cart.diskSideSize);
	fdsSync(nes);
}

// A state's bools made 0 or 1, its side one of the disk's (or none), the head on that side (at its end
// only once it has stopped there), the drive's wait no longer than the spin-up, and its sound's fields
// in range
static bool fdsLoaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	struct Fds* f = FD;
	static const struct StateBool bools[] = {
		STATE_BOOL(struct Fds, timerRepeat), STATE_BOOL(struct Fds, timerEnabled), STATE_BOOL(struct Fds, timerIrq),
		STATE_BOOL(struct Fds, diskIrq), STATE_BOOL(struct Fds, diskEnabled), STATE_BOOL(struct Fds, soundEnabled),
		STATE_BOOL(struct Fds, transferred), STATE_BOOL(struct Fds, endOfHead), STATE_BOOL(struct Fds, scanning),
		STATE_BOOL(struct Fds, gapEnded), STATE_BOOL(struct Fds, changing), STATE_BOOL(struct Fds, noSuchSide),
		STATE_BOOL(struct Fds, bounce), STATE_BOOL(struct Fds, biosWaits),
	};
	stateBools(f, bools, sizeof(bools) / sizeof(bools[0]));
	if (f->side < -1 || f->side >= nes->cart.diskSides) {
		return false;
	}
	uint32_t const end = nes->cart.diskSideSize;
	if (f->position > end || (f->position == end && !f->endOfHead)) {
		return false;
	}
	f->delay = within(f->delay, 0, SPIN_UP);
	fdsSoundLoaded(&f->sound);
	return true;
}

const struct Board boardFds = {
	.name = "FDS", .reset = fdsReset, .write = fdsWrite, .read = fdsRead, .cpuCycles = fdsCycles, .cpuQuiet = fdsQuiet, .audioSum = fdsAudioSum,
	.sync = fdsSync, .loaded = fdsLoaded, .stateSize = sizeof(struct Fds), .saveExtra = fdsSaveExtra, .loadExtra = fdsLoadExtra,
	.out = fdsOut,
};

int fdsSide(struct NES* nes) {
	return nes->board == &boardFds ? FD->side : -1;
}

// The drive's motor runs with a disk in it: the game is loading or saving
bool fdsBusy(struct NES* nes) {
	return nes->board == &boardFds && FD->side >= 0 && FD->scanning;
}

void fdsInsert(struct NES* nes, int side) {
	if (nes->board == &boardFds && side < nes->cart.diskSides) {
		nesBoardSync(nes);
		changeSide(nes, side);
		FD->changing = false;
		// The drive's switch bounces, as in waitForSide()
		FD->bounce = side >= 0;
		FD->changes = FD->returns = 0;
	}
}

// Disk images: fwNES's (a 16-byte header, then sides of 65500 bytes) or the bare sides, each block
// as its type byte and data with no gaps or CRCs

static size_t blockLength(const uint8_t* side, size_t at, uint16_t* fileSize) {
	switch (side[at]) {
	case 1:
		return 56;
	case 2:
		return 2;
	case 3:
		*fileSize = side[at + 13] | side[at + 14] << 8;
		return 16;
	case 4:
		return 1 + *fileSize;
	default:
		return 0;
	}
}

// One side as the drive reads it; returns the bytes used
static size_t buildSide(const uint8_t* side, uint8_t* out, size_t outSize) {
	size_t at = 0, o = LEAD_GAP;
	uint16_t fileSize = 0;
	int expect = 1;
	while (at < FDS_SIDE_BYTES) {
		uint8_t type = side[at];
		// Blocks run 1, 2, then pairs of 3 and 4
		if (type != expect && !(expect == 3 && type == 3)) {
			break;
		}
		size_t length = blockLength(side, at, &fileSize);
		if (!length || at + length > FDS_SIDE_BYTES || o + 1 + length + 2 + BLOCK_GAP > outSize) {
			break;
		}
		out[o] = 0x80;
		uint16_t crc = crcByte(0, 0x80);
		for (size_t i = 0; i < length; i++) {
			out[o + 1 + i] = side[at + i];
			crc = crcByte(crc, side[at + i]);
		}
		o += 1 + length;
		out[o++] = crc & 0xFF;
		out[o++] = crc >> 8;
		o += BLOCK_GAP;
		at += length;
		expect = type == 1 ? 2 : type == 2 ? 3 : type == 3 ? 4 : 3;
	}
	return o;
}

bool fdsCartLoad(struct NES* nes, const uint8_t* data, size_t size) {
	struct Cart* cart = &nes->cart;
	if (size >= 16 && !memcmp(data, "FDS\x1A", 4)) {
		data += 16;
		size -= 16;
	}
	int sides = (int) (size / FDS_SIDE_BYTES);
	if (!sides || data[0] != 1 || memcmp(data + 1, "*NINTENDO-HVC*", 14) || !nes->fdsBios) {
		return false;
	}
	memset(cart->header, 0, sizeof(cart->header));
	cart->hasTrainer = false;
	cart->battery = false;
	cart->batterySize = 0;
	cart->vram = cart->misc = NULL;
	cart->vramSize = cart->miscSize = 0;
	cart->mapper = 20;
	cart->submapper = 0;
	cart->jumper = -1;
	cart->nes2 = false;
	cart->region = REGION_NTSC;
	cart->mirroring = MIRROR_HORIZONTAL;
	cart->prgSize = 0x2000;
	cart->prg = malloc(cart->prgSize);
	memcpy(cart->prg, nes->fdsBios, cart->prgSize);
	cart->chrSize = 0x2000;
	cart->chrRam = true;
	cart->chr = calloc(1, cart->chrSize);
	cart->wramSize = 0x8000;
	cart->wram = calloc(1, cart->wramSize);
	cart->diskSides = sides;
	cart->diskSideSize = 0x14000;
	uint8_t* scratch = calloc(1, 0x40000);
	for (int s = 0; s < sides; s++) {
		size_t used = buildSide(data + s * FDS_SIDE_BYTES, scratch, 0x40000);
		uint32_t need = (uint32_t) ((used + 0x2000 + 0xFFF) & ~0xFFF);
		if (need > cart->diskSideSize) {
			cart->diskSideSize = need;
		}
	}
	cart->disk = calloc(sides, cart->diskSideSize);
	for (int s = 0; s < sides; s++) {
		buildSide(data + s * FDS_SIDE_BYTES, cart->disk + s * cart->diskSideSize, cart->diskSideSize);
	}
	free(scratch);
	cart->prgCrc = crc32(0, data, (uInt) (sides * FDS_SIDE_BYTES));
	return true;
}
