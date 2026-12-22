/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "mmc3.h"

// MMC3 (4) and the boards built on it. A variant can rewrite each 8 KB PRG and 1 KB CHR bank the
// chip asks for, and take over mirroring and work RAM, which is how most pirate MMC3 boards differ.

static void defaultPrg(struct NES* nes, uint16_t address, int bank) {
	prg8(nes, address, bank);
}

static void defaultChr(struct NES* nes, uint16_t address, int bank) {
	chr1(nes, address, bank);
}

static const struct Mmc3Variant standard = { NULL, NULL, NULL, NULL };

static inline const struct Mmc3Variant* variant(struct NES* nes) {
	return nes->board->data ? nes->board->data : &standard;
}

void mmc3Sync(struct NES* nes) {
	struct Mmc3* m = STATE(Mmc3);
	const struct Mmc3Variant* v = variant(nes);
	void (*prg)(struct NES*, uint16_t, int) = v->prg ? v->prg : defaultPrg;
	void (*chr)(struct NES*, uint16_t, int) = v->chr ? v->chr : defaultChr;

	if (m->select & 0x40) {
		prg(nes, 0x8000, 0xFE);
		prg(nes, 0xC000, m->banks[6]);
	} else {
		prg(nes, 0x8000, m->banks[6]);
		prg(nes, 0xC000, 0xFE);
	}
	prg(nes, 0xA000, m->banks[7]);
	prg(nes, 0xE000, 0xFF);

	uint16_t a12 = (m->select & 0x80) ? 0x1000 : 0;
	chr(nes, 0x0000 ^ a12, m->banks[0] & 0xFE);
	chr(nes, 0x0400 ^ a12, m->banks[0] | 1);
	chr(nes, 0x0800 ^ a12, m->banks[1] & 0xFE);
	chr(nes, 0x0C00 ^ a12, m->banks[1] | 1);
	for (int i = 0; i < 4; i++) {
		chr(nes, (0x1000 + i * 0x400) ^ a12, m->banks[2 + i]);
	}

	if (v->mirror) {
		v->mirror(nes);
	} else if (nes->cart.mirroring != MIRROR_FOUR) {
		nesSetMirroring(nes, (m->mirroring & 1) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
	}
	if (v->wram) {
		v->wram(nes);
	} else if (m->wramControl & 0x80) {
		nesMapWram(nes, 0x6000, 0x2000, 0, !(m->wramControl & 0x40));
	} else {
		nesUnmapPrg(nes, 0x6000, 0x2000);
	}
}

void mmc3Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Mmc3* m = STATE(Mmc3);
	if (address < 0x8000) {
		return;
	}
	switch (address & 0xE001) {
	case 0x8000:
		m->select = value;
		break;
	case 0x8001:
		m->banks[m->select & 7] = value;
		break;
	case 0xA000:
		m->mirroring = value;
		break;
	case 0xA001:
		m->wramControl = value;
		break;
	case 0xC000:
		m->latch = value;
		return;
	case 0xC001:
		m->counter = 0;
		m->reload = true;
		return;
	case 0xE000:
		m->irqEnabled = false;
		nesSetIrq(nes, IRQ_MAPPER, false);
		return;
	case 0xE001:
		m->irqEnabled = true;
		return;
	}
	mmc3Sync(nes);
}

static void mmc3Irq(struct NES* nes) {
	struct Mmc3* m = STATE(Mmc3);
	if (m->counter == 0 && m->irqEnabled) {
		nesSetIrq(nes, IRQ_MAPPER, true);
	}
}

// M2 rises (clock 7 of each CPU cycle) in (from, to]
static int m2Rises(struct NES* nes, uint64_t from, uint64_t to) {
	int64_t period = nes->cpuPeriod;
	int64_t origin = (int64_t) nes->slotTick + 7;
	int64_t a = (int64_t) from - origin, b = (int64_t) to - origin;
	int64_t fa = a >= 0 ? a / period : -((-a + period - 1) / period);
	int64_t fb = b >= 0 ? b / period : -((-b + period - 1) / period);
	return fb - fa;
}

// A12 rising after three M2 rises with it low clocks the counter (after TriCNES)
void mmc3PpuBus(struct NES* nes, uint16_t address) {
	struct Mmc3* m = STATE(Mmc3);
	bool a12 = address & 0x1000;
	if (a12 == m->a12) {
		return;
	}
	if (!a12) {
		m->a12LowSince = nes->ppu.dotTick;
	} else if (m2Rises(nes, m->a12LowSince, nes->ppu.dotTick) >= 3) {
		if (m->reload) {
			m->counter = m->latch;
			m->reload = false;
			mmc3Irq(nes);
		} else if (--m->counter == 0) {
			mmc3Irq(nes);
		} else if (m->counter == 255) {
			// The old MMC3A (submapper 4) doesn't fire on this reload, only on counting down to 0 or a
			// reload $C001 asked for
			m->counter = m->latch;
			if (!(nes->cart.mapper == 4 && nes->cart.submapper == 4)) {
				mmc3Irq(nes);
			}
		}
	}
	m->a12 = a12;
}

// Each counter clock needs A12 low for three M2 rises, so at least eight dots apart
int mmc3IrqQuietDots(struct NES* nes) {
	struct Mmc3* m = STATE(Mmc3);
	if (!m->irqEnabled) {
		return 1 << 20;
	}
	// Raised, the IRQ stays so until a $E000 write (which catches the PPU up first) whatever the counter
	// does: games that leave it enabled with a latch of 0, under SEI, never lower it
	if (nes->cpu.irqLine & IRQ_MAPPER) {
		return 1 << 20;
	}
	const struct Ppu* ppu = &nes->ppu;
	int safe = (m->reload || m->counter == 0) ? m->latch : m->counter - 1;
	// A12 risen on the bus but not shown here yet: the next dot shows it, and may be the clock that counts
	if (!safe && (ppu->addressBus & 0x1000) && !m->a12) {
		return 0;
	}
	// A register access still on its way moves the bus (the exact PPU's $2007 through its latches)
	bool const landing = ppu->delay2001 | ppu->delay2006 | ppu->vramReadStep | ppu->vramWriteStep |
		(nes->exactPpu && ppuDataLatched(ppu));
	// Rendering off, the bus holds v: only the CPU's accesses to the PPU move it, and each of those
	// asks again (the exact PPU's fetches follow $2001 a dot or two later)
	bool const shown = ppu->showBg | ppu->showSprites | (nes->exactPpu &&
		(ppu->showBgDelayed | ppu->showSpritesDelayed | ppu->showBgInstant | ppu->showSpritesInstant));
	if (!shown && !landing) {
		return 1 << 20;
	}
	// With 8x8 sprites A12 stays low long enough to count at most once a line; 8x16 sprites can
	// switch tables from slot to slot
	int dots = nes->ppu.tall || safe < 2 ? safe * 8 : (safe - 1) * 341;
	// With the background at $0000 and the sprites at $1000 that's only in the sprite fetches (dots
	// 257-320 of a line that renders), unless a register access still on its way moves the bus
	if (!ppu->bgTable && (ppu->tall || ppu->spriteTable) && (ppu->showBg || ppu->showSprites) && !landing) {
		int line = ppu->scanline, dot = ppu->dot, pre = nes->region == REGION_NTSC ? 261 : 311;
		int ahead;
		if ((line < 240 || line == pre) && dot <= 320) {
			// Partway through the sprite fetches the next clock may be now, and the lines after can clock
			// from their dot 257, earlier in the line than this
			ahead = 256 - dot;
		} else {
			ahead = (line < 239 || line == pre ? 1 : pre - line) * 341 - dot + 256;
		}
		int fetches = ahead + safe / (ppu->tall ? 8 : 1) * 341 - 2;
		dots = fetches > dots ? fetches : dots;
	}
	// With the background at $1000 and 8x8 sprites at $0000, A12 stays low from dot 257 to the first
	// background fetch at 325 (shown on dot 326) and from 337 into the next line's first (shown on dot
	// 6); the background tiles between hold it low for 4 dots, too short to count. So it can count
	// only on dots 6 and 326 of a line that renders: the IRQ waits for the safe + 1'th of those.
	if (ppu->bgTable && !ppu->spriteTable && !ppu->tall && (ppu->showBg || ppu->showSprites) && !landing) {
		int const pre = nes->region == REGION_NTSC ? 261 : 311, lines = pre + 1;
		int line = ppu->scanline, dot = ppu->dot, passed = 0, points = safe + 1;
		// Dots from here to each point in turn, line by line
		for (int guard = 0; guard < 2 * lines; guard++) {
			bool const renders = line < 240 || line == pre;
			if (renders) {
				if (dot < 6) {
					if (--points == 0) {
						passed += 6 - dot;
						break;
					}
				}
				if (dot < 326) {
					if (--points == 0) {
						passed += 326 - dot;
						break;
					}
				}
			}
			passed += 341 - dot;
			dot = 0;
			line = line == pre ? 0 : line + 1;
		}
		// The point's dot itself can change the IRQ, and a margin as the other bounds keep
		int const quiet = points == 0 ? passed - 2 : 1 << 20;
		dots = quiet > dots ? quiet : dots;
	}
	return dots;
}

void mmc3Reset(struct NES* nes, bool hard) {
	struct Mmc3* m = STATE(Mmc3);
	if (hard) {
		static const uint8_t banks[8] = { 0, 2, 4, 5, 6, 7, 0, 1 };
		memcpy(m->banks, banks, sizeof(banks));
		m->wramControl = 0x80;
	}
	nes->watchPpuBus = true;
	mmc3Sync(nes);
}

// A state's bools made 0 or 1, and the dot A12 last went low one its PPU has reached: no later than
// its clock, give or take the run of dots the fast PPU shows ahead of it (2^24 master clocks is many
// frames), and small enough that m2Rises()'s signed sums can't overflow
bool mmc3Loaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = {
		STATE_BOOL(struct Mmc3, reload), STATE_BOOL(struct Mmc3, irqEnabled), STATE_BOOL(struct Mmc3, a12),
	};
	stateBools(STATE(Mmc3), bools, sizeof(bools) / sizeof(bools[0]));
	uint64_t const since = STATE(Mmc3)->a12LowSince;
	return since < (uint64_t) 1 << 62 && since <= nes->ppu.dotTick + ((uint64_t) 1 << 24);
}

bool boardWritesFrom8000(struct NES* nes, uint16_t address, uint8_t value) {
	(void) nes;
	(void) value;
	return address >= 0x8000;
}

// mmc3Write's registers that change what the PPU fetches or the IRQ: $8000 when it flips the CHR
// inversion, the CHR banks, mirroring and the IRQ's. Not the work RAM, the PRG banks or their mode, or
// the RAM's protection.
static bool mmc3WritesFollowPpu(struct NES* nes, uint16_t address, uint8_t value) {
	const struct Mmc3* m = STATE(Mmc3);
	switch (address < 0x8000 ? 0 : address & 0xE001) {
	case 0:
		return false;
	case 0x8000:
		return ((value ^ m->select) & 0x80) != 0;
	case 0x8001:
		return (m->select & 7) < 6;
	case 0xA001:
		return false;
	}
	return true;
}

// A board on mmc3Write as it is
#define MMC3_BOARD_RAM(var, label, variantData) \
	const struct Board var = { .name = label, .reset = mmc3Reset, .write = mmc3Write, .writesFollowPpu = mmc3WritesFollowPpu, \
		.ppuBus = mmc3PpuBus, .busA12 = true, .irqQuietDots = mmc3IrqQuietDots, .sync = mmc3Sync, .loaded = mmc3Loaded, \
		.stateSize = sizeof(struct Mmc3), .data = variantData }

#define MMC3_BOARD(var, label, variantData, writer) \
	const struct Board var = { .name = label, .reset = mmc3Reset, .write = writer, .ppuBus = mmc3PpuBus, .busA12 = true, \
		.irqQuietDots = mmc3IrqQuietDots, .sync = mmc3Sync, .loaded = mmc3Loaded, .stateSize = sizeof(struct Mmc3), \
		.data = variantData }

MMC3_BOARD_RAM(boardMmc3, "MMC3", NULL);

// MMC6 (4.1): 1 KB of RAM in the chip at $7000-$7FFF (mirrored), the save. $A001 lets each 512-byte
// half be read, and written when it can also be read; it takes writes once $8000 bit 5 has enabled
// the RAM (bit 0 kept as the mark). A half that can't be read reads 0, and both such leave the bus open.
static void mmc6Wram(struct NES* nes) {
	nesUnmapPrg(nes, 0x6000, 0x2000);
	nes->readHooks |= 1 << 7;
}

static uint8_t mmc6Read(struct NES* nes, uint16_t address) {
	struct Mmc3* m = STATE(Mmc3);
	if (!(m->wramControl & 0xA0)) {
		return nes->cpu.openBus;
	}
	return m->wramControl & (address & 0x200 ? 0x80 : 0x20) ? nes->cart.wram[address & 0x3FF] : 0;
}

static void mmc6Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Mmc3* m = STATE(Mmc3);
	if (address >= 0x7000 && address < 0x8000) {
		uint8_t const half = address & 0x200 ? 0xC0 : 0x30;
		if ((m->wramControl & half) == half) {
			nes->cart.wram[address & 0x3FF] = value;
		}
		return;
	}
	if ((address & 0xE001) == 0xA001) {
		if ((m->wramControl & 1) || (m->select & 0x20)) {
			m->wramControl = value | 1;
		}
		return;
	}
	mmc3Write(nes, address, value);
}

static void mmc6Reset(struct NES* nes, bool hard) {
	mmc3Reset(nes, hard);
	if (hard) {
		STATE(Mmc3)->wramControl = 0;
	}
}

static const struct Mmc3Variant mmc6Variant = { .wram = mmc6Wram };

const struct Board boardMmc6 = { .name = "MMC6", .reset = mmc6Reset, .write = mmc6Write, .read = mmc6Read, .ppuBus = mmc3PpuBus,
	.busA12 = true, .irqQuietDots = mmc3IrqQuietDots, .sync = mmc3Sync, .loaded = mmc3Loaded, .stateSize = sizeof(struct Mmc3),
	.data = &mmc6Variant };

// TxSROM (118): each name table follows bit 7 of the CHR bank at its slot in $0000-$0FFF
static void txsromChr(struct NES* nes, uint16_t address, int bank) {
	chr1(nes, address, bank);
	if (address < 0x1000) {
		nesSetNametable(nes, address >> 10, nes->ppu.ntRam + ((bank >> 7) & 1) * 0x400);
	}
}

static void noMirroring(struct NES* nes) {
}

static const struct Mmc3Variant txsrom = { NULL, txsromChr, noMirroring, NULL };
MMC3_BOARD_RAM(boardTxsrom, "TxSROM", &txsrom);

// TQROM (119): CHR banks with bit 6 set are 8 KB of CHR RAM
static void tqromChr(struct NES* nes, uint16_t address, int bank) {
	if (bank & 0x40) {
		nesMapVram(nes, address, 0x400, bank & 7);
	} else {
		chr1(nes, address, bank & 0x3F);
	}
}

static const struct Mmc3Variant tqrom = { NULL, tqromChr, NULL, NULL };
MMC3_BOARD_RAM(boardTqrom, "TQROM", &tqrom);

// Namco 108 (206) and its relatives: MMC3's bank registers only, PRG mode 0, no CHR inversion,
// IRQ or work RAM, mirroring from the board
struct Namco108Variant {
	void (*chr)(struct NES*);
	bool screenSelect;
};

static void namco108Sync(struct NES* nes) {
	struct Mmc3* m = STATE(Mmc3);
	const struct Namco108Variant* v = nes->board->data;
	// The chip has 4 bank bits; 6, as MMC3 has, reach the larger ROMs translations use, and wrap to
	// the same banks on the original carts
	prg8(nes, 0x8000, m->banks[6] & 0x3F);
	prg8(nes, 0xA000, m->banks[7] & 0x3F);
	prg8(nes, 0xC000, -2);
	prg8(nes, 0xE000, -1);
	if (v && v->chr) {
		v->chr(nes);
	} else {
		chr2(nes, 0x0000, (m->banks[0] & 0x3F) >> 1);
		chr2(nes, 0x0800, (m->banks[1] & 0x3F) >> 1);
		for (int i = 0; i < 4; i++) {
			chr1(nes, 0x1000 + i * 0x400, m->banks[2 + i] & 0x3F);
		}
	}
	if (v && v->screenSelect) {
		nesSetMirroring(nes, (m->select & 0x40) ? MIRROR_SCREEN_B : MIRROR_SCREEN_A);
	}
}

// The chip sees A15 and A0 only: its registers fill $8000-$FFFF
static void namco108Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct Mmc3* m = STATE(Mmc3);
	if (address < 0x8000) {
		return;
	}
	if (address & 1) {
		m->banks[m->select & 7] = value;
	} else {
		m->select = value;
	}
	namco108Sync(nes);
}

static void namco108Reset(struct NES* nes, bool hard) {
	if (hard) {
		// The PRG banks in order, as FCEUmm starts them, for 32 KB games that never set them
		memset(nes->boardState, 0, sizeof(struct Mmc3));
		STATE(Mmc3)->banks[7] = 1;
	}
	namco108Sync(nes);
}

#define NAMCO108_BOARD(var, label, variantData) \
	const struct Board var = { .name = label, .reset = namco108Reset, .write = namco108Write, .sync = namco108Sync, \
		.loaded = mmc3Loaded, .stateSize = sizeof(struct Mmc3), .data = variantData }

NAMCO108_BOARD(boardNamco108, "Namco 108", NULL);

// 3446 (76): four 2 KB CHR banks from R2-R5
static void namco3446Chr(struct NES* nes) {
	struct Mmc3* m = STATE(Mmc3);
	for (int i = 0; i < 4; i++) {
		chr2(nes, i * 0x800, m->banks[2 + i] & 0x3F);
	}
}

static const struct Namco108Variant namco3446 = { namco3446Chr, false };
NAMCO108_BOARD(boardNamco3446, "Namco 3446", &namco3446);

// 3433 (88) and 3453 (154): the 1 KB banks come from the upper 64 KB; 3453 also picks one screen
static void namco3433Chr(struct NES* nes) {
	struct Mmc3* m = STATE(Mmc3);
	chr2(nes, 0x0000, (m->banks[0] & 0x3F) >> 1);
	chr2(nes, 0x0800, (m->banks[1] & 0x3F) >> 1);
	for (int i = 0; i < 4; i++) {
		chr1(nes, 0x1000 + i * 0x400, m->banks[2 + i] | 0x40);
	}
}

static const struct Namco108Variant namco3433 = { namco3433Chr, false };
NAMCO108_BOARD(boardNamco3433, "Namco 3433", &namco3433);
static const struct Namco108Variant namco3453 = { namco3433Chr, true };
NAMCO108_BOARD(boardNamco3453, "Namco 3453", &namco3453);

// 3425 (95): bit 5 of the 2 KB CHR banks picks each half's name table page
static void namco3425Chr(struct NES* nes) {
	struct Mmc3* m = STATE(Mmc3);
	chr2(nes, 0x0000, (m->banks[0] & 0x1F) >> 1);
	chr2(nes, 0x0800, (m->banks[1] & 0x1F) >> 1);
	for (int i = 0; i < 4; i++) {
		chr1(nes, 0x1000 + i * 0x400, m->banks[2 + i] & 0x1F);
	}
	int a = (m->banks[0] >> 5) & 1, b = (m->banks[1] >> 5) & 1;
	mirrorPages(nes, a, a, b, b);
}

static const struct Namco108Variant namco3425 = { namco3425Chr, false };
NAMCO108_BOARD(boardNamco3425, "Namco 3425", &namco3425);

// RAMBO-1 (64, and 158 with TxSROM-style name tables): sixteen registers, a 1 KB CHR mode, a third
// switchable PRG bank, and an IRQ clocked by A12 or by every fourth CPU cycle
#define RAMBO_REGS(m) ((m)->extra)

static void ramboSync(struct NES* nes) {
	struct Mmc3* m = STATE(Mmc3);
	uint8_t* r = RAMBO_REGS(m);
	// Counting CPU cycles, the board doesn't look at the PPU's bus
	nes->watchPpuBus = !m->extra[16];
	if (m->select & 0x40) {
		prg8(nes, 0x8000, r[15]);
		prg8(nes, 0xA000, r[6]);
		prg8(nes, 0xC000, r[7]);
	} else {
		prg8(nes, 0x8000, r[6]);
		prg8(nes, 0xA000, r[7]);
		prg8(nes, 0xC000, r[15]);
	}
	prg8(nes, 0xE000, -1);
	uint16_t a12 = (m->select & 0x80) ? 0x1000 : 0;
	int banks[8];
	if (m->select & 0x20) {
		banks[0] = r[0];
		banks[1] = r[8];
		banks[2] = r[1];
		banks[3] = r[9];
	} else {
		banks[0] = r[0] & 0xFE;
		banks[1] = r[0] | 1;
		banks[2] = r[1] & 0xFE;
		banks[3] = r[1] | 1;
	}
	for (int i = 0; i < 4; i++) {
		banks[4 + i] = r[2 + i];
	}
	for (int i = 0; i < 8; i++) {
		uint16_t address = (i * 0x400) ^ a12;
		chr1(nes, address, banks[i]);
		if (nes->cart.mapper == 158 && address < 0x1000) {
			nesSetNametable(nes, address >> 10, nes->ppu.ntRam + ((banks[i] >> 7) & 1) * 0x400);
		}
	}
	if (nes->cart.mapper != 158) {
		nesSetMirroring(nes, (m->mirroring & 1) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
	}
}

static void ramboWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct Mmc3* m = STATE(Mmc3);
	// The CPU-cycle counter as it is at this write; its quiet stretch is worked out again after it
	nesBoardWriteSync(nes);
	switch (address & 0xE001) {
	case 0x8000:
		m->select = value;
		break;
	case 0x8001:
		RAMBO_REGS(m)[m->select & 15] = value;
		break;
	case 0xA000:
		m->mirroring = value;
		break;
	case 0xC001:
		// Bit 0 picks the CPU-cycle clock; extra[16] holds the mode, extra[17] the prescaler. Counting
		// CPU cycles, the board doesn't look at the PPU's bus.
		m->extra[16] = value & 1;
		m->extra[17] = 0;
		nes->watchPpuBus = !m->extra[16];
		mmc3Write(nes, address, value);
		return;
	default:
		mmc3Write(nes, address, value);
		return;
	}
	ramboSync(nes);
}

// Counting A12's rises it's an MMC3's counter, shown the bus as an MMC3 is (so the PPU's MMC3 paths
// serve it); counting CPU cycles it doesn't look, and its IRQ doesn't follow the PPU
static int ramboIrqQuietDots(struct NES* nes) {
	return STATE(Mmc3)->extra[16] ? 1 << 20 : mmc3IrqQuietDots(nes);
}

// The counter in its CPU-cycle mode: clocked every 4 cycles, reloading at 0 (or when asked), the IRQ
// when it reaches 0
static void ramboClock(struct Mmc3* m, bool* irq) {
	if (m->reload || m->counter == 0) {
		m->counter = m->latch;
		m->reload = false;
	} else {
		m->counter--;
	}
	if (m->counter == 0 && m->irqEnabled) {
		*irq = true;
	}
}

// The counter through cycles CPU cycles; the IRQ comes on the last, if at all, as ramboQuiet() keeps it
// there
static void ramboCycles(struct NES* nes, int cycles) {
	struct Mmc3* m = STATE(Mmc3);
	if (!m->extra[16]) {
		return;
	}
	bool irq = false;
	// The prescaler's low 2 bits come round to 0 on the cycle after it shows 3
	int const first = 4 - (m->extra[17] & 3);
	int clocks = cycles >= first ? 1 + (cycles - first) / 4 : 0;
	m->extra[17] = (uint8_t) (m->extra[17] + cycles);
	while (clocks--) {
		ramboClock(m, &irq);
	}
	if (irq) {
		nesSetIrq(nes, IRQ_MAPPER, true);
	}
}

// Cycles that can pass before a clock raises the IRQ, worked out clock by clock on a copy
static int ramboQuiet(struct NES* nes) {
	const struct Mmc3* m = STATE(Mmc3);
	if (!m->extra[16] || !m->irqEnabled) {
		return 0xFFFE;
	}
	struct Mmc3 copy = *m;
	int const first = 4 - (m->extra[17] & 3);
	for (int n = 0; n < 260; n++) {
		bool irq = false;
		ramboClock(&copy, &irq);
		if (irq) {
			int const quiet = first - 1 + n * 4;
			return quiet < 0xFFFE ? quiet : 0xFFFE;
		}
	}
	return 0xFFFE;
}

// After a state loads: the bus watched by the mode the state has (1.3's watched it in either mode)
static void ramboLoaded(struct NES* nes, const uint8_t* in) {
	(void) in;
	nes->watchPpuBus = !STATE(Mmc3)->extra[16];
}

static void ramboReset(struct NES* nes, bool hard) {
	if (hard) {
		memset(nes->boardState, 0, sizeof(struct Mmc3));
	}
	ramboSync(nes);
}

const struct Board boardRambo = {
	.name = "RAMBO-1", .reset = ramboReset, .write = ramboWrite, .ppuBus = mmc3PpuBus, .busA12 = true, .cpuCycles = ramboCycles, .cpuQuiet = ramboQuiet,
	.irqQuietDots = ramboIrqQuietDots, .sync = ramboSync, .loaded = mmc3Loaded, .stateSize = sizeof(struct Mmc3),
	.loadExtra = ramboLoaded,
};
