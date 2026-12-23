/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "mmc3.h"

// Small boards from homebrew and later multicarts, each from its NESdev Wiki page: the NSF-style
// 4 KB board (31), the CIRAM-as-CHR board (218), the PB011003 NROM/UNROM multicart (314) and the
// BATMAP-000 ASIC (399).

// Mapper 31: eight 4 KB PRG banks, as an NSF's, written at $5000-$5FFF (address bits 0-2 pick the
// slot); the one at $F000 starts at the last bank and keeps its banks through Reset
struct Nsf4k {
	uint8_t banks[8];
};

static void m31Sync(struct NES* nes) {
	for (int i = 0; i < 8; i++) {
		nesMapPrg(nes, 0x8000 + i * 0x1000, 0x1000, STATE(Nsf4k)->banks[i]);
	}
	nesMapChr(nes, 0, 0x2000, 0);
}

static void m31Write(struct NES* nes, uint16_t address, uint8_t value) {
	if ((address & 0xF000) == 0x5000) {
		STATE(Nsf4k)->banks[address & 7] = value;
		m31Sync(nes);
	}
}

static void m31Reset(struct NES* nes, bool hard) {
	if (hard) {
		memset(STATE(Nsf4k)->banks, 0, 8);
		STATE(Nsf4k)->banks[7] = 0xFF;
	}
	m31Sync(nes);
}

const struct Board board31 = {
	.name = "Mapper 31", .reset = m31Reset, .write = m31Write, .writesFollowPpu = boardWritesFrom8000, .sync = m31Sync,
	.stateSize = sizeof(struct Nsf4k),
};

// Mapper 218: no CHR chip; the console's 2 KB CIRAM is always selected and holds the patterns too.
// Which PPU address line drives CIRAM A10 (header byte 6: bit 0 and the alternative-layout bit 3)
// sets both: A10 or A11 give 2 KB shared by tiles and two name tables, A12 or A13 one screen, with
// 1 KB of tiles (A12's first half, A13's own page)
static int m218Line(const struct NES* nes) {
	uint8_t const flags = nes->cart.header[6];
	return ((flags & 8) ? 12 : 10) + ((flags & 8) ? (flags & 1) : !(flags & 1));
}

static void m218Sync(struct NES* nes) {
	int const line = m218Line(nes);
	for (int page = 0; page < 16; page++) {
		uint16_t const address = (uint16_t) (page * 0x400);
		nes->chrPages[page] = nes->ppu.ntRam + ((address >> line) & 1) * 0x400;
		nes->chrWritable[page] = true;
	}
}

static void m218Reset(struct NES* nes, bool hard) {
	(void) hard;
	nesMapPrg(nes, 0x8000, 0x4000, 0);
	nesMapPrg(nes, 0xC000, 0x4000, 1);
	m218Sync(nes);
}

const struct Board board218 = {
	.name = "Mapper 218", .reset = m218Reset, .sync = m218Sync,
};

// Mapper 314 (PB011003-3x1, BMC-64in1NoRepeat): $5000-$5002 (mirrored every 4 at $5xxx) pick NROM or
// UNROM, a 32 KB bank and PRG A21, mirroring and an 8 KB CHR bank; in UNROM mode a latch at
// $8000-$FFFF picks 16 KB within the 128 KB the outer bank lies in, the last of them at $C000
struct M314 {
	uint8_t regs[3], latch;
};

static void m314Sync(struct NES* nes) {
	struct M314* s = STATE(M314);
	int const bank32 = (s->regs[0] & 1) << 6 | (s->regs[1] & 0x3F);
	if (!(s->regs[0] & 0x80)) {
		int const outer = (bank32 << 1) & ~7;
		prg16(nes, 0x8000, outer | (s->latch & 7));
		prg16(nes, 0xC000, outer | 7);
	} else if (s->regs[1] & 0x80) {
		prg32(nes, bank32);
	} else {
		int const bank16 = bank32 << 1 | (s->regs[1] >> 6 & 1);
		prg16(nes, 0x8000, bank16);
		prg16(nes, 0xC000, bank16);
	}
	chr8(nes, (s->regs[2] & 0x0F) << 2 | (s->regs[0] >> 1 & 3));
	nesSetMirroring(nes, (s->regs[0] & 0x20) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
}

static void m314Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct M314* s = STATE(M314);
	if ((address & 0xF000) == 0x5000 && (address & 3) < 3) {
		s->regs[address & 3] = value;
	} else if (address >= 0x8000) {
		s->latch = value;
	} else {
		return;
	}
	m314Sync(nes);
}

static void m314Reset(struct NES* nes, bool hard) {
	(void) hard;
	struct M314* s = STATE(M314);
	s->regs[0] = 0x80;
	s->regs[1] = 0x43;
	s->regs[2] = s->latch = 0;
	m314Sync(nes);
}

const struct Board board314 = {
	.name = "BMC-64in1NoRepeat", .reset = m314Reset, .write = m314Write, .sync = m314Sync,
	.stateSize = sizeof(struct M314),
};

// Mapper 399 (BATMAP-000): 8 KB PRG at $8000 fixed to the first bank and at $E000 to the last, two
// switchable 8 KB at $A000 and $C000 ($8001, bit 7 picks which), two 4 KB CHR banks ($8000, bit 7
// picks which); mirroring and the scanline IRQ are MMC3's, at MMC3's addresses. Submapper 1's board
// has each register $2000 lower and the second-last 8 KB bank fixed at $6000-$7FFF (traced from its
// one game, which runs from $6000, sets its banks at $E000/$E001, the IRQ's latch and reload at
// $A000/$A001, and disables and enables it at $C000/$C001)
#define M399 STATE(Mmc3)->extra

static void m399Prg(struct NES* nes, uint16_t address, int bank) {
	(void) bank;
	if (nes->cart.submapper == 1) {
		nesMapPrg(nes, 0x6000, 0x2000, -2);
	}
	switch (address) {
	case 0x8000:
		prg8(nes, 0x8000, 0);
		break;
	case 0xA000:
		prg8(nes, 0xA000, M399[2]);
		break;
	case 0xC000:
		prg8(nes, 0xC000, M399[3]);
		break;
	default:
		prg8(nes, 0xE000, -1);
		break;
	}
}

static void m399Chr(struct NES* nes, uint16_t address, int bank) {
	(void) bank;
	int const half = address >> 12;
	nesMapChr(nes, address, 0x400, M399[half] * 4 + ((address >> 10) & 3));
}

static void m399Write(struct NES* nes, uint16_t address, uint8_t value) {
	if (address >= 0x8000 && nes->cart.submapper == 1) {
		address = (uint16_t) (0x8000 | ((address + 0x2000) & 0x7FFF));
	}
	if (address >= 0x8000 && address < 0xA000) {
		if (address & 1) {
			M399[2 + (value >> 7)] = value & 0x7F;
		} else {
			M399[value >> 7] = value & 7;
		}
		mmc3Sync(nes);
		return;
	}
	mmc3Write(nes, address, value);
}

static void m399Wram(struct NES* nes) {
	if (nes->cart.submapper == 1) {
		return;
	}
	nesMapWram(nes, 0x6000, 0x2000, 0, true);
}

static void m399Reset(struct NES* nes, bool hard) {
	uint8_t* e = M399;
	e[0] = 0;
	e[1] = 1;
	e[2] = 1;
	e[3] = 2;
	mmc3Reset(nes, hard);
}

static const struct Mmc3Variant m399 = { m399Prg, m399Chr, NULL, m399Wram };

const struct Board board399 = {
	.name = "BATMAP-000", .reset = m399Reset, .write = m399Write, .ppuBus = mmc3PpuBus, .busA12 = true,
	.irqQuietDots = mmc3IrqQuietDots, .sync = mmc3Sync, .loaded = mmc3Loaded, .stateSize = sizeof(struct Mmc3), .data = &m399,
};

// UNL-DRIPGAME (284), Quietust's FPGA board, from his document and the NESdev Wiki: 16 KB PRG at
// $8000 with the last bank at $C000, four 2 KB CHR banks, mirroring, a CPU-cycle IRQ, an attribute
// for every name table byte (written at $C000-$C7FF, mirrored to $FFFF, kept in the cart's extra name
// table space) and two 8-bit sample channels with 256-byte FIFOs. Registers are written at
// $8000-$BFFF (address bits 0-3); $4800 reads a DIP switch and the FPGA's ready flag, $5000 and $5800
// each channel's FIFO full and empty flags.
struct DripChannel {
	uint8_t fifo[256];
	uint8_t head, count;
	bool full, playing;
	uint8_t sample, periodLow, periodHigh;
	uint16_t timer;
};

struct Drip {
	struct DripChannel channel[2];
	uint8_t prg, chr[4], control, irqLow;
	uint16_t irqCounter;
	bool irqEnabled;
	uint16_t lastNametable;
};

#define DRIP STATE(Drip)

static uint16_t dripPeriod(const struct DripChannel* c) {
	return (uint16_t) ((c->periodHigh & 0x0F) << 8 | c->periodLow);
}

// The next sample from the FIFO, or silence when it's empty
static void dripNext(struct DripChannel* c) {
	if (!c->count && !c->full) {
		c->playing = false;
		return;
	}
	c->sample = c->fifo[c->head++];
	c->count--;
	c->full = false;
	c->timer = dripPeriod(c);
}

static void dripSync(struct NES* nes) {
	struct Drip* d = DRIP;
	prg16(nes, 0x8000, d->prg & 0x0F);
	prg16(nes, 0xC000, -1);
	for (int i = 0; i < 4; i++) {
		chr2(nes, (uint16_t) (i * 0x800), d->chr[i] & 0x0F);
	}
	static const enum Mirroring mirrors[4] = { MIRROR_VERTICAL, MIRROR_HORIZONTAL, MIRROR_SCREEN_A, MIRROR_SCREEN_B };
	nesSetMirroring(nes, mirrors[d->control & 3]);
	nesMapWram(nes, 0x6000, 0x2000, 0, d->control & 8);
}

static void dripWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct Drip* d = DRIP;
	if (address >= 0xC000) {
		nes->cart.extraNt[address & 0x7FF] = value & 3;
		return;
	}
	if (address < 0x8000) {
		return;
	}
	int const reg = address & 0x0F;
	if (reg < 8) {
		struct DripChannel* c = &d->channel[reg >> 2];
		switch (reg & 3) {
		case 0:
			c->head = c->count = 0;
			c->full = c->playing = false;
			c->timer = dripPeriod(c);
			break;
		case 1:
			if (!c->full) {
				c->fifo[(uint8_t) (c->head + c->count)] = value;
				c->count++;
				c->full = c->count == 0;
			}
			if (!c->playing) {
				c->playing = true;
				dripNext(c);
			}
			break;
		case 2:
			c->periodLow = value;
			break;
		default:
			c->periodHigh = value;
			break;
		}
		return;
	}
	switch (reg) {
	case 8:
		d->irqLow = value;
		return;
	case 9:
		d->irqCounter = (uint16_t) ((value & 0x7F) << 8 | d->irqLow);
		d->irqEnabled = value & 0x80;
		nesSetIrq(nes, IRQ_MAPPER, false);
		return;
	case 10:
		d->control = value;
		break;
	case 11:
		d->prg = value;
		break;
	default:
		d->chr[reg - 12] = value;
		break;
	}
	dripSync(nes);
}

static uint8_t dripRead(struct NES* nes, uint16_t address) {
	if (address < 0x4800) {
		return nes->cpu.openBus;
	}
	if (address < 0x5000) {
		nes->hasJumper = true;
		return (uint8_t) ((jumperSetting(nes) & 1) << 7 | 0x64);
	}
	const struct DripChannel* c = &DRIP->channel[(address >> 11) & 1];
	return (uint8_t) ((c->full ? 0x80 : 0) | (!c->count && !c->full ? 0x40 : 0) | (nes->cpu.openBus & 0x3F));
}

static void dripCycle(struct NES* nes) {
	struct Drip* d = DRIP;
	if (d->irqEnabled && d->irqCounter && !--d->irqCounter) {
		d->irqEnabled = false;
		nesSetIrq(nes, IRQ_MAPPER, true);
	}
	for (int i = 0; i < 2; i++) {
		struct DripChannel* c = &d->channel[i];
		if (c->playing && (!c->timer || !--c->timer)) {
			dripNext(c);
		}
	}
}

// Each channel's sample less its $80 bias, on for volume + 1 of every 16 cycles: its average
static int dripAudio(struct NES* nes) {
	int sum = 0;
	for (int i = 0; i < 2; i++) {
		const struct DripChannel* c = &DRIP->channel[i];
		if (c->playing) {
			sum += (c->sample - 0x80) * ((c->periodHigh >> 4) + 1);
		}
	}
	return sum * 5;
}

// The attribute fetch after each name table fetch, from that byte's own attribute while they're on
static uint8_t dripPpuRead(struct NES* nes, uint16_t address) {
	struct Drip* d = DRIP;
	uint8_t* page = nes->chrPages[(address >> 10) & 15];
	uint8_t const value = page ? page[address & 0x3FF] : 0;
	const struct Ppu* ppu = &nes->ppu;
	bool const rendering = (ppu->showBg || ppu->showSprites) && (ppu->scanline < 240 || ppu->scanline >= 261);
	if (address < 0x2000 || !(d->control & 4) || !rendering || ppu->spriteFetch || !page) {
		return value;
	}
	if ((address & 0x3FF) < 0x3C0) {
		d->lastNametable = (uint16_t) (((page - nes->ppu.ntRam) & 0x400) | (address & 0x3FF));
		return value;
	}
	return (uint8_t) (nes->cart.extraNt[d->lastNametable & 0x7FF] * 0x55);
}

static void dripReset(struct NES* nes, bool hard) {
	struct Drip* d = DRIP;
	if (hard) {
		memset(d, 0, sizeof(*d));
		memset(nes->cart.extraNt, 0, sizeof(nes->cart.extraNt));
	}
	d->irqEnabled = false;
	nesSetIrq(nes, IRQ_MAPPER, false);
	nes->readHooks |= 1 << 4 | 1 << 5;
	nes->ppuReadHook = true;
	dripSync(nes);
}

static bool dripLoaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = { STATE_BOOL(struct Drip, channel[0].full), STATE_BOOL(struct Drip, channel[0].playing),
		STATE_BOOL(struct Drip, channel[1].full), STATE_BOOL(struct Drip, channel[1].playing), STATE_BOOL(struct Drip, irqEnabled) };
	stateBools(DRIP, bools, sizeof(bools) / sizeof(bools[0]));
	return true;
}

const struct Board boardDrip = {
	.name = "UNL-DRIPGAME", .reset = dripReset, .write = dripWrite, .read = dripRead, .ppuRead = dripPpuRead,
	.cpuCycle = dripCycle, .audio = dripAudio, .sync = dripSync, .loaded = dripLoaded, .stateSize = sizeof(struct Drip),
};
