/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "mmc1.h"
#include "mmc3.h"

// Arcade cabinets and store displays that are an NES with a selection of cartridge games. What each
// board does is after MAME's drivers: multigam.cpp and famibox.cpp (Mariusz Wojcieszek), cham24.cpp
// and nes_m8.cpp (kmg). A cabinet's coin slot or selection button is input.vsCoin[0], its DIP
// switches input.vsDip.

// The multigame boards: a control program in ROM at $5000-$7FFF, which has the menu, the coins and
// the clock, 2 KB more of CPU RAM at $0800, and game ROMs it banks. The games' NMI vectors point into
// it, so it runs beside them. arcade.c puts the control ROM last in PRG ROM, by CPU address.
//
// The larger boards also have logic that acts as a cartridge's mapper, chosen with the game.
enum { MODE_LATCH, MODE_MENU, MODE_UNROM, MODE_MMC1, MODE_MMC3 };

struct Multigame {
	struct Mmc3 mmc3;
	struct Mmc1 mmc1;
	uint8_t mode;
	// The control program's bank registers, and the game's own latch
	uint8_t prg, chr, latch;
	// The super game boards take a new $5001 with the $5002 write that follows it
	uint8_t nextPrg;
	uint8_t switches;
};

static int multigameType(const struct NES* nes) {
	return nes->cart.submapper;
}

static uint32_t controlRom(const struct NES* nes) {
	return nes->cart.prgSize - (multigameType(nes) == CABINET_SUPER_GAME ? 0x10000 : 0x8000);
}

// A game's part of the ROMs under the MMC1 or MMC3 logic: the first bank and how many, in 8 KB of PRG
// ROM and 1 KB of CHR ROM
struct GameRom {
	int prg, prgBanks, chr, chrBanks;
};

static struct GameRom gameRom(struct NES* nes) {
	const struct Multigame* m = STATE(Multigame);
	if (multigameType(nes) != CABINET_SUPER_GAME) {
		return (struct GameRom) { 0xA0000 / 0x2000, 32, 0x60000 / 0x400, 128 };
	}
	// $5001 bits 0-4 count 128 KB and bit 5 is set for a game that small, as $5002's bits 0-3 and 6 are
	// for CHR ROM
	return (struct GameRom) { (m->prg & 0x1F) * 16, m->prg & 0x20 ? 16 : 32, (m->chr & 0x0F) * 128, m->chr & 0x40 ? 128 : 256 };
}

static void multigamePrg(struct NES* nes, uint16_t address, int bank) {
	struct GameRom const rom = gameRom(nes);
	prg8(nes, address, rom.prg + (bank & (rom.prgBanks - 1)));
}

// $5002 bit 5 is set when the game has CHR ROM; the others use the board's 8 KB of RAM
static bool chrRom(struct NES* nes) {
	return multigameType(nes) != CABINET_SUPER_GAME || (STATE(Multigame)->chr & 0x20);
}

static void multigameChr(struct NES* nes, uint16_t address, int bank) {
	struct GameRom const rom = gameRom(nes);
	if (chrRom(nes)) {
		chr1(nes, address, rom.chr + (bank & (rom.chrBanks - 1)));
	} else {
		nesMapVram(nes, address, 0x400, bank);
	}
}

static void controlAt6000(struct NES* nes) {
	nesMapPrg(nes, 0x6000, 0x2000, (int) ((controlRom(nes) + 0x6000) / 0x2000));
}

// The RAM an MMC3 cartridge has there, once the game turns it on. It starts as a copy of the control
// program: one game turns it on and then calls the program in it (as MAME's multigam.cpp found), while
// another keeps its variables there.
static void multigameWram(struct NES* nes) {
	if (STATE(Multigame)->mmc3.wramControl & 0x80) {
		nesMapWram(nes, 0x6000, 0x2000, 0, !(STATE(Multigame)->mmc3.wramControl & 0x40));
	} else {
		controlAt6000(nes);
	}
}

static const struct Mmc3Variant multigameMmc3 = { multigamePrg, multigameChr, NULL, multigameWram };

static void multigameMmc1Sync(struct NES* nes) {
	const struct Mmc1* m = &STATE(Multigame)->mmc1;
	static const enum Mirroring mirrors[4] = { MIRROR_SCREEN_A, MIRROR_SCREEN_B, MIRROR_VERTICAL, MIRROR_HORIZONTAL };
	nesSetMirroring(nes, mirrors[m->control & 3]);
	// 16 KB banks at $8000 and $C000
	int const mode = (m->control >> 2) & 3;
	int const low = mode == 3 ? m->prg : mode == 2 ? 0 : m->prg & ~1;
	int const high = mode == 3 ? 0x0F : mode == 2 ? m->prg : m->prg | 1;
	for (int i = 0; i < 2; i++) {
		multigamePrg(nes, (uint16_t) (0x8000 + i * 0x2000), low * 2 + i);
		multigamePrg(nes, (uint16_t) (0xC000 + i * 0x2000), high * 2 + i);
	}
	int const chr0 = m->control & 0x10 ? m->chr0 : m->chr0 & ~1;
	int const chr1Bank = m->control & 0x10 ? m->chr1 : m->chr0 | 1;
	for (int i = 0; i < 4; i++) {
		multigameChr(nes, (uint16_t) (i * 0x400), chr0 * 4 + i);
		multigameChr(nes, (uint16_t) (0x1000 + i * 0x400), chr1Bank * 4 + i);
	}
}

static void multigameSync(struct NES* nes) {
	const struct Multigame* m = STATE(Multigame);
	nes->watchPpuBus = m->mode == MODE_MMC3;
	nesMapPrg(nes, 0x5000, 0x1000, (int) ((controlRom(nes) + 0x5000) / 0x1000));
	if (m->mode == MODE_MMC3) {
		mmc3Sync(nes);
		return;
	}
	controlAt6000(nes);
	switch (m->mode) {
	case MODE_LATCH: {
		// Bit 7: 32 KB, or 16 KB twice
		int const banks = (int) (controlRom(nes) / 0x4000), bank = m->prg & 0x7F;
		prg16(nes, 0x8000, (m->prg & 0x80 ? bank & ~1 : bank) % banks);
		prg16(nes, 0xC000, (m->prg & 0x80 ? bank | 1 : bank) % banks);
		// Bit 7: the game's writes to its ROM choose among four banks, as on a CNROM cartridge
		chr8(nes, m->chr & 0x80 ? (m->chr & 0x3C) | (m->latch & 3) : m->chr & 0x3F);
		nesSetMirroring(nes, m->chr & 0x40 ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
		return;
	}
	case MODE_MMC1:
		multigameMmc1Sync(nes);
		return;
	case MODE_MENU:
		prg32(nes, (int) ((controlRom(nes) + 0x8000) / 0x8000));
		break;
	case MODE_UNROM:
		for (int i = 0; i < 2; i++) {
			multigamePrg(nes, (uint16_t) (0x8000 + i * 0x2000), (m->latch & 7) * 2 + i);
			multigamePrg(nes, (uint16_t) (0xC000 + i * 0x2000), 14 + i);
		}
		break;
	}
	for (int i = 0; i < 8; i++) {
		multigameChr(nes, (uint16_t) (i * 0x400), i);
	}
	nesSetMirroring(nes, MIRROR_VERTICAL);
}

// The logic a game is on, starting as at power-on
static void multigameMode(struct NES* nes, int mode) {
	struct Multigame* m = STATE(Multigame);
	static const uint8_t banks[8] = { 0, 2, 4, 5, 6, 7, 0, 1 };
	memset(&m->mmc3, 0, sizeof(m->mmc3));
	memcpy(m->mmc3.banks, banks, sizeof(banks));
	memset(&m->mmc1, 0, sizeof(m->mmc1));
	m->mmc1.control = 0x0E;
	m->mode = (uint8_t) mode;
	m->latch = 0;
	if (mode == MODE_MMC3) {
		memcpy(nes->cart.wram, nes->cart.prg + controlRom(nes) + 0x6000, 0x2000);
	}
	nesSetIrq(nes, IRQ_MAPPER, false);
}

static void multigameSelectPrg(struct NES* nes, uint8_t value) {
	struct Multigame* m = STATE(Multigame);
	m->prg = value;
	// On the boards with MMC3 logic it goes with the 256 KB ROM at $A0000
	int const mode = multigameType(nes) == CABINET_MULTIGAME_MMC3 && value == 0xA8 ? MODE_MMC3 : MODE_LATCH;
	if (mode != m->mode) {
		multigameMode(nes, mode);
	}
	multigameSync(nes);
}

static void multigameSelectChr(struct NES* nes, uint8_t value) {
	STATE(Multigame)->chr = value;
	STATE(Multigame)->latch = value & 3;
	multigameSync(nes);
}

static void superGameSelect(struct NES* nes, uint8_t chr) {
	struct Multigame* m = STATE(Multigame);
	m->prg = m->nextPrg;
	m->chr = chr;
	multigameMode(nes, !(m->prg & 0x80) ? MODE_MENU : !(m->prg & 0x40) ? MODE_UNROM : chr & 0x10 ? MODE_MMC3 : MODE_MMC1);
	multigameSync(nes);
}

static void multigameWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct Multigame* m = STATE(Multigame);
	if (address >= 0x8000) {
		switch (m->mode) {
		case MODE_MMC3:
			mmc3Write(nes, address, value);
			break;
		case MODE_MMC1:
			if (mmc1Take(nes, &m->mmc1, address, value)) {
				multigameSync(nes);
			}
			break;
		case MODE_LATCH:
		case MODE_UNROM:
			m->latch = value;
			multigameSync(nes);
			break;
		}
		return;
	}
	switch (multigameType(nes)) {
	case CABINET_MULTIGAME:
		if (address == 0x6FFF) {
			multigameSelectPrg(nes, value);
		} else if (address == 0x7FFF) {
			multigameSelectChr(nes, value);
		}
		break;
	case CABINET_MULTIGAME_MMC3:
		if (address == 0x5001) {
			multigameSelectPrg(nes, value);
		} else if (address == 0x5003) {
			multigameSelectChr(nes, value);
		}
		break;
	case CABINET_SUPER_GAME:
		if (address == 0x5001) {
			m->nextPrg = value;
		} else if (address == 0x5002) {
			superGameSelect(nes, value);
		}
		break;
	}
}

static uint8_t multigameRead(struct NES* nes, uint16_t address) {
	struct Multigame* m = STATE(Multigame);
	const struct InputConfig* in = &nes->input;
	if (address < 0x5000) {
		return address == 0x4FFF ? (uint8_t) ((in->vsDip & 0x1F) | in->vsCoin[0] << 7) : nes->cpu.openBus;
	}
	if (address == 0x5FFF && multigameType(nes) != CABINET_SUPER_GAME) {
		// The DIP switches one a read, and the coin
		uint8_t const bit = m->switches & 1;
		m->switches >>= 1;
		return bit | (uint8_t) (in->vsCoin[0] << 1);
	}
	return nes->prgPages[5][address & 0xFFF];
}

// $4016's strobe falling loads the DIP switches' shift register with the controllers'
static void multigameOut(struct NES* nes, uint8_t value) {
	if (!(value & 1)) {
		STATE(Multigame)->switches = nes->input.vsDip;
	}
}

static void multigameReset(struct NES* nes, bool hard) {
	(void) hard;
	struct Multigame* m = STATE(Multigame);
	bool const super = multigameType(nes) == CABINET_SUPER_GAME;
	nes->ram4k = true;
	nes->readHooks |= super ? 1 << 4 : 1 << 5;
	m->prg = super ? 0 : 1;
	m->chr = m->nextPrg = 0;
	multigameMode(nes, super ? MODE_MENU : MODE_LATCH);
	multigameSync(nes);
}

static bool multigameLoaded(struct NES* nes, const uint8_t* extra) {
	struct Multigame* m = STATE(Multigame);
	m->mmc1.count = m->mmc1.count > 4 ? 0 : m->mmc1.count;
	return m->mode <= MODE_MMC3 && mmc3Loaded(nes, extra);
}

static const struct Board boardMultigame = {
	.name = "Multigame cabinet", .reset = multigameReset, .write = multigameWrite, .read = multigameRead, .out = multigameOut,
	.ppuBus = mmc3PpuBus, .busA12 = true, .irqQuietDots = mmc3IrqQuietDots, .sync = multigameSync, .loaded = multigameLoaded,
	.stateSize = sizeof(struct Multigame), .data = &multigameMmc3,
};

// The board with the game on DIP switches has its bank registers at $3000 and $3FFF, over the PPU's
static bool dipsOwns(struct NES* nes, uint16_t address) {
	(void) nes;
	return address == 0x3000 || address == 0x3FFF;
}

static void dipsRegister(struct NES* nes, uint16_t address, uint8_t value) {
	if (address == 0x3000) {
		multigameSelectPrg(nes, value);
	} else if (address == 0x3FFF) {
		multigameSelectChr(nes, value);
	}
}

static uint8_t dipsRegisterRead(struct NES* nes, uint16_t address) {
	(void) address;
	return nes->cpu.openBus;
}

static const struct Board boardMultigameDips = {
	.name = "Multigame cabinet (DIP switches)", .reset = multigameReset, .write = multigameWrite, .read = multigameRead,
	.ownsRegister = dipsOwns, .registerWrite = dipsRegister, .registerRead = dipsRegisterRead, .out = multigameOut,
	.sync = multigameSync, .loaded = multigameLoaded, .stateSize = sizeof(struct Multigame), .data = &multigameMmc3,
};

// The address latch of multicart 225, but starting in the menu's bank, the last but one
struct AddressLatch {
	uint16_t address;
};

static void addressSync(struct NES* nes) {
	uint16_t const a = STATE(AddressLatch)->address;
	int const bank = (a >> 6) & 0x3F;
	prg16(nes, 0x8000, a & 0x1000 ? bank : bank & ~1);
	prg16(nes, 0xC000, a & 0x1000 ? bank : bank | 1);
	chr8(nes, a & 0x3F);
	nesSetMirroring(nes, a & 0x2000 ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
}

static void addressWrite(struct NES* nes, uint16_t address, uint8_t value) {
	(void) value;
	if (address >= 0x8000) {
		STATE(AddressLatch)->address = address;
		addressSync(nes);
	}
}

static void addressReset(struct NES* nes, bool hard) {
	(void) hard;
	STATE(AddressLatch)->address = (uint16_t) (0x1000 | ((nes->cart.prgSize / 0x4000 - 2) & 0x3F) << 6);
	addressSync(nes);
}

static const struct Board boardAddressLatch = {
	.name = "Multigame cabinet (address latch)", .reset = addressReset, .write = addressWrite, .writesFollowPpu = boardWritesFrom8000,
	.sync = addressSync, .stateSize = sizeof(struct AddressLatch),
};

// The boxes and displays: 16 games of 32 KB of PRG and 8 KB of CHR ROM, one at a time in the
// cartridge's place

static int const framesPerSecond = 60;

static void slotSync(struct NES* nes, int slot, bool horizontal) {
	prg32(nes, slot);
	chr8(nes, slot);
	nesSetMirroring(nes, horizontal ? MIRROR_HORIZONTAL : MIRROR_VERTICAL);
}

// The M8 store display: its button, or the play time running out, resets the console on the next game
struct M8 {
	uint8_t game;
	bool pressed;
	uint32_t framesLeft;
};

static void m8Sync(struct NES* nes) {
	// Each game's mirroring switch on the board, as MAME has them set for each set's games
	static const uint16_t horizontal[3] = { 0xCEB0, 0x710A, 0xF11A };
	int const game = STATE(M8)->game & 15;
	slotSync(nes, game, (horizontal[nes->cart.submapper - CABINET_M8] >> game) & 1);
}

// The knob at the back: 20 seconds, 3, 6 or 25 minutes
static uint32_t m8Time(const struct NES* nes) {
	uint8_t const knob = nes->input.vsDip;
	return (uint32_t) ((knob & 1 ? 20 : knob & 2 ? 180 : knob & 4 ? 360 : 1500) * framesPerSecond);
}

static bool m8Frame(struct NES* nes) {
	struct M8* m = STATE(M8);
	bool const pressed = nes->input.vsCoin[0], press = pressed && !m->pressed;
	m->pressed = pressed;
	if (!press && m->framesLeft && --m->framesLeft) {
		return false;
	}
	m->game = (m->game + 1) & 15;
	m->framesLeft = m8Time(nes);
	return true;
}

static void m8Reset(struct NES* nes, bool hard) {
	if (hard) {
		STATE(M8)->framesLeft = m8Time(nes);
	}
	m8Sync(nes);
}

static bool m8Loaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = { STATE_BOOL(struct M8, pressed) };
	stateBools(STATE(M8), bools, 1);
	return true;
}

static const struct Board boardM8 = {
	.name = "M8 store display", .reset = m8Reset, .frame = m8Frame, .sync = m8Sync, .loaded = m8Loaded, .stateSize = sizeof(struct M8),
};

// The hotel box: a menu and 15 games in three columns of five. Its registers at $5000-$5FFF name what
// reset the console, count coins and the attract mode's time, and pick the game; the menu's program
// reads them after each reset. 8 KB of CPU RAM and 8 KB of work RAM.
struct Box {
	uint8_t slot;
	uint8_t mask, cause;
	// $5003's down counter, at 6.8274 Hz, and the clock it has counted to
	uint8_t attract;
	uint64_t attractClock;
	uint8_t money, control;
	bool coinIn;
	uint8_t coins;
	uint32_t framesLeft;
};

enum { BOX_ATTRACT = 0x02, BOX_MONEY = 0x10 };

static void boxSync(struct NES* nes) {
	// Horizontal mirroring by slot; the menu's is the box's, the station's vertical
	uint16_t const horizontal = nes->cart.submapper == CABINET_BOX ? 0xA88B : 0xA88A;
	int const slot = STATE(Box)->slot & 15;
	slotSync(nes, slot, (horizontal >> slot) & 1);
	nesMapWram(nes, 0x6000, 0x2000, 0, true);
}

static uint64_t attractPeriod(const struct NES* nes) {
	return (uint64_t) (1789773 / 6.8274) * nes->cpuPeriod;
}

static void boxWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct Box* b = STATE(Box);
	if (address < 0x5000 || address >= 0x6000) {
		return;
	}
	switch (address & 7) {
	case 0:
		b->mask = value;
		break;
	case 1:
		b->money = value;
		break;
	case 3:
		b->attract = value;
		b->attractClock = nes->masterClock;
		break;
	case 4: {
		// The slot, and its column in bits 4-5: a slot not in the column is the menu's
		int const slot = value & 15;
		b->slot = slot && (slot - 1) / 5 + 1 == ((value >> 4) & 3) ? (uint8_t) slot : 0;
		boxSync(nes);
		break;
	}
	case 5:
		b->control = value;
		break;
	}
}

static uint8_t boxRead(struct NES* nes, uint16_t address) {
	struct Box* b = STATE(Box);
	switch (address & 7) {
	case 0: {
		uint8_t const cause = b->cause;
		b->cause = 0xFF;
		return cause;
	}
	case 2:
		// Switches 7 and 8 are the mode; 8 is turned over, so that all off is coin mode, as MAME sets it
		return nes->input.vsDip ^ 0x80;
	case 3:
		// The key switch at On, and whether there's credit
		return 0x01 | (b->coins ? 0x40 : 0);
	case 7:
		return 0x02 | (b->control & 4 ? 0 : 4);
	}
	return 0;
}

static bool boxFrame(struct NES* nes) {
	struct Box* b = STATE(Box);
	bool const coin = nes->input.vsCoin[0], dropped = coin && !b->coinIn;
	uint8_t cause = 0;
	b->coinIn = coin;
	uint32_t const play = (uint32_t) ((b->money == 0x22 ? 1200 : 600) * framesPerSecond);
	if (dropped && b->coins < 99) {
		if (!b->coins++) {
			b->framesLeft = play;
			cause |= BOX_MONEY;
		}
	} else if (b->coins && (!b->framesLeft || !--b->framesLeft)) {
		b->framesLeft = play;
		if (!--b->coins) {
			cause |= BOX_MONEY;
		}
	}
	uint64_t const period = attractPeriod(nes);
	while (b->attract && nes->masterClock - b->attractClock >= period) {
		b->attractClock += period;
		if (!--b->attract) {
			cause |= BOX_ATTRACT;
		}
	}
	cause &= b->mask;
	if (!cause) {
		return false;
	}
	b->cause &= (uint8_t) ~cause;
	b->slot = 0;
	return true;
}

// $5005 bit 6 cuts the controllers off, and bit 7 clear crosses them over
static uint8_t boxPads(struct NES* nes, int port, uint8_t pad) {
	uint8_t const control = STATE(Box)->control;
	return control & 0x40 ? 0 : control & 0x80 ? pad : nes->pads[port ^ 1];
}

static void boxReset(struct NES* nes, bool hard) {
	struct Box* b = STATE(Box);
	nes->ram4k = nes->ram8k = true;
	nes->readHooks |= 1 << 5;
	if (hard) {
		b->cause = 0xFF;
	}
	b->slot = 0;
	boxSync(nes);
}

static bool boxLoaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = { STATE_BOOL(struct Box, coinIn) };
	struct Box* b = STATE(Box);
	stateBools(b, bools, 1);
	// The counter never lags its clock by more than a few frames
	return b->attractClock <= nes->masterClock;
}

static const struct Board boardBox = {
	.name = "Hotel game box", .reset = boxReset, .write = boxWrite, .read = boxRead, .frame = boxFrame, .padLines = boxPads,
	.sync = boxSync, .loaded = boxLoaded, .stateSize = sizeof(struct Box),
};

const struct Board* cabinetFind(int submapper) {
	switch (submapper) {
	case CABINET_MULTIGAME:
	case CABINET_MULTIGAME_MMC3:
	case CABINET_SUPER_GAME:
		return &boardMultigame;
	case CABINET_MULTIGAME_DIPS:
		return &boardMultigameDips;
	case CABINET_ADDRESS_LATCH:
		return &boardAddressLatch;
	case CABINET_BOX:
	case CABINET_STATION:
		return &boardBox;
	case CABINET_M8:
	case CABINET_M8_SET2:
	case CABINET_M8_SET3:
		return &boardM8;
	case CABINET_VS_BOOTLEG:
		return &boardVsBootleg;
	}
	return NULL;
}
