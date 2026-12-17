/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"

// V.R. Technology's VT02/VT03 "OneBus" (256): an NES on one chip whose program and pattern data share
// one flash. Bank registers at $4100-$410B, pattern banks at $2012-$201A, MMC3-like writes at
// $8000-$FFFF and a line timer IRQ. VT03's 16-colour tiles and 12-bit colours are drawn over each line
// the PPU has finished. See docs/notes/vt.md.

struct OneBus {
	uint8_t r41[12];
	// $2010-$201F
	uint8_t r20[16];
	int16_t timer;
	bool running, irqOn;
	// $4034, the palette ($3F00-$3F7F colours' low bytes, $3F80-$3FFF their high ones), and where the
	// line being drawn started
	uint8_t dma;
	uint8_t palette[256];
	uint16_t lineV;
	uint8_t lineX;
	int16_t lineAt;
	// A VT369's: $2008, $2020-$2024, $2040-$2049, $2050, the multiplier and divider ($4130-$4137),
	// $410C-$41FF as last written, and the new DMA's low source byte ($4024)
	uint8_t r2008, r202x[5], r204x[10], r2050;
	uint8_t alu[8];
	uint8_t r41x[256];
	uint8_t dmaLow;
};

#define OB STATE(OneBus)

// The scrambled chips by NES 2.0 submapper (1 Waixing VT03, 2 Power Joy, 3 Zechess/Hummer, 4 Sports,
// 5 Waixing VT02): the bank of $2012-$2017 each of those addresses reaches, the one each of MMC3's
// commands 0-5 reaches ($2012-$2017 as 2-7), and whether $4107 and $4108 (and commands 6 and 7) swap
static const uint8_t ppuOrder[6][6] = {
	{ 0, 1, 2, 3, 4, 5 }, { 1, 0, 5, 4, 3, 2 }, { 0, 1, 2, 3, 4, 5 }, { 5, 4, 3, 2, 0, 1 }, { 2, 5, 0, 4, 3, 1 },
	{ 1, 0, 5, 4, 3, 2 },
};
static const uint8_t mmc3Order[6][6] = {
	{ 6, 7, 2, 3, 4, 5 }, { 5, 4, 3, 2, 7, 6 }, { 6, 7, 2, 3, 4, 5 }, { 6, 7, 2, 3, 4, 5 }, { 6, 7, 2, 3, 4, 5 },
	{ 6, 7, 2, 3, 4, 5 },
};

// A VT09 or later chip: 4 KB of CPU RAM, and DMA to the palette alike in NTSC and PAL
static bool vt09(const struct NES* nes) {
	return nes->cart.nes2 && (nes->cart.header[7] & 3) == 3 && (nes->cart.header[13] & 0x0F) >= 8 &&
		(nes->cart.header[13] & 0x0F) <= 10;
}

// A VT369 (NES 2.0 extended console type 10)
static bool vt369(const struct NES* nes) {
	return nes->cart.nes2 && (nes->cart.header[7] & 3) == 3 && (nes->cart.header[13] & 0x0F) == 10;
}

static int scramble(const struct NES* nes) {
	return nes->cart.submapper <= 5 ? nes->cart.submapper : 0;
}

// $2010-$201F as the register written or read: $2012-$2017 in the chip's order
static int register20(const struct NES* nes, uint16_t address) {
	int r = address & 0xF;
	return r >= 2 && r <= 7 ? 2 + ppuOrder[scramble(nes)][r - 2] : r;
}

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
	return (bank & ~high[mix]) | (s->r20[0xA] & high[mix]);
}

static int chrPage(const struct OneBus* s, uint16_t a) {
	int bank = chrBank(s, a);
	return bank < 0 ? 0 : (s->r41[0] & 0x0F) << 11 | (s->r20[8] >> 4 & 7) << 8 | bank;
}

// A pattern byte as the VT03 fetches it: in the extended modes the bank's top bits are eva, and a
// 16-colour tile's planes 2 and 3 (upper) follow its planes 0 and 1
static uint8_t vtFetch(struct NES* nes, const struct OneBus* s, uint16_t a, bool upper, bool four, bool extended, int eva) {
	int bank = chrBank(s, a);
	if (bank < 0) {
		return 0;
	}
	uint32_t at = extended ? (uint32_t) (s->r41[0] & 0x0F) << 21 | (uint32_t) bank << 13 | eva << 10 | (a & 0x3FF)
		: (uint32_t) (s->r41[0] & 0x0F) << 21 | (s->r20[8] >> 4 & 7) << 18 | (uint32_t) bank << 10 | (a & 0x3FF);
	if (four) {
		at = s->r20[0] & 0x40 ? at << 1 | upper : ((at & ~0xFu) << 1) | upper << 4 | (at & 0xF);
	}
	return nes->cart.chr[at % nes->cart.chrSize];
}

static inline int bit(uint8_t b, int i) {
	return b >> (7 - i) & 1;
}

// A pen's colour: 12 bits from the palette's two halves (marked $1000 for the frontend), or an NES colour
static uint16_t vtColor(const struct NES* nes, const struct OneBus* s, int pen) {
	const struct Ppu* ppu = &nes->ppu;
	if (s->r20[0] & 0x80) {
		return 0x1000 | (s->palette[pen] & 0x3F) | (s->palette[pen | 0x80] & 0x3F) << 6;
	}
	return (s->palette[pen] & (ppu->gray ? 0x30 : 0x3F)) | (ppu->emphRed ? 0x40 : 0) | (ppu->emphGreen ? 0x80 : 0) |
		(ppu->emphBlue ? 0x100 : 0);
}

// A whole line again, from where it started: 16-colour tiles and sprites, 16-pixel-wide sprites, the
// extended modes' banks and the 12-bit colours
static void vtLine(struct NES* nes, const struct OneBus* s, int line) {
	const struct Ppu* ppu = &nes->ppu;
	uint8_t mode = s->r20[0];
	bool bgFour = mode & 2, spFour = mode & 4, bgExt = mode & 0x10, spExt = mode & 8, wide = (mode & 5) == 5;
	uint8_t bg[256] = { 0 }, sp[256] = { 0 }, behind[256] = { 0 };
	if (ppu->showBg) {
		uint16_t v = s->lineV;
		int fineY = v >> 12 & 7;
		for (int t = 0; t < 33; t++) {
			uint16_t nt = 0x2000 | (v & 0xFFF);
			uint8_t tile = nes->chrPages[nt >> 10][nt & 0x3FF];
			uint16_t ad = 0x23C0 | (v & 0x0C00) | (v >> 4 & 0x38) | (v >> 2 & 7);
			int attr = nes->chrPages[ad >> 10][ad & 0x3FF] >> ((v >> 4 & 4) | (v & 2)) & 3;
			int eva = attr | ((s->r20[1] & 2) ? (s->r41[6] & 1) << 2 : (s->r20[8] & 8) >> 1);
			uint16_t a = (ppu->bgTable ? 0x1000 : 0) | tile << 4 | fineY;
			uint8_t p0 = vtFetch(nes, s, a, false, bgFour, bgExt, eva), p1 = vtFetch(nes, s, a + 8, false, bgFour, bgExt, eva);
			uint8_t p2 = bgFour ? vtFetch(nes, s, a, true, true, bgExt, eva) : 0;
			uint8_t p3 = bgFour ? vtFetch(nes, s, a + 8, true, true, bgExt, eva) : 0;
			for (int i = 0; i < 8; i++) {
				int x = t * 8 + i - s->lineX;
				if (x < 0 || x > 255 || (x < 8 && !ppu->showBgLeft)) {
					continue;
				}
				int pix = bit(p0, i) | bit(p1, i) << 1 | bit(p2, i) << 5 | bit(p3, i) << 6;
				bg[x] = pix ? pix + (bgFour && bgExt ? 0 : 4 * attr) : 0;
			}
			if ((v & 0x1F) == 0x1F) {
				v = (v & ~0x1F) ^ 0x400;
			} else {
				v++;
			}
		}
	}
	if (ppu->showSprites) {
		int height = ppu->tall ? 16 : 8, width = wide ? 16 : 8, count = 0;
		for (int i = 0; i < 64; i++) {
			const uint8_t* o = &ppu->oam[i * 4];
			int row = line - (o[0] + 1);
			if (row < 0 || row >= height) {
				continue;
			}
			if (++count > 8 && !nes->noSpriteLimit) {
				break;
			}
			if (o[2] & 0x80) {
				row = height - 1 - row;
			}
			uint16_t a = height == 16 ? (o[1] & 1) << 12 | (o[1] & 0xFE) << 4 | (row & 8) << 1 | (row & 7)
				: (ppu->spriteTable ? 0x1000 : 0) | o[1] << 4 | row;
			int eva = o[2] >> 2 & 7;
			uint8_t p0 = vtFetch(nes, s, a, false, spFour, spExt, eva), p1 = vtFetch(nes, s, a + 8, false, spFour, spExt, eva);
			uint8_t p2 = spFour ? vtFetch(nes, s, a, true, true, spExt, eva) : 0;
			uint8_t p3 = spFour ? vtFetch(nes, s, a + 8, true, true, spExt, eva) : 0;
			for (int px = 0; px < width; px++) {
				int x = o[3] + px;
				if (x > 255 || (x < 8 && !ppu->showSpritesLeft) || sp[x]) {
					continue;
				}
				int q = o[2] & 0x40 ? width - 1 - px : px, pix;
				if (wide) {
					pix = q < 8 ? bit(p0, q) | bit(p1, q) << 1 : bit(p2, q - 8) | bit(p3, q - 8) << 1;
				} else {
					pix = bit(p0, q) | bit(p1, q) << 1 | bit(p2, q) << 5 | bit(p3, q) << 6;
				}
				if (pix) {
					sp[x] = (uint8_t) (0x10 + 4 * (o[2] & 3) + pix);
					behind[x] = o[2] & 0x20;
				}
			}
		}
	}
	uint16_t* out = &nes->frameBuffer[line * NES_WIDTH];
	for (int x = 0; x < 256; x++) {
		int pen = bg[x];
		if (sp[x] && (!pen || !behind[x])) {
			pen = sp[x];
		}
		out[x] = vtColor(nes, s, pen);
	}
}

static void onebusSync(struct NES* nes) {
	struct OneBus* s = OB;
	bool two = s->r41[0xB] & 0x40, swap = s->r41[5] & 0x40;
	prg8(nes, 0x8000, prgBank(s, two || !swap ? (swap ? s->r41[9] : s->r41[7]) : 0xFE));
	prg8(nes, 0xA000, prgBank(s, s->r41[8]));
	prg8(nes, 0xC000, prgBank(s, two || swap ? (swap ? s->r41[7] : s->r41[9]) : 0xFE));
	prg8(nes, 0xE000, prgBank(s, 0xFF));
	// A VT369's $411C bit 6 puts a program bank at $6000, chosen by $4112
	if (vt369(nes)) {
		if (s->r41x[0x1C] & 0x40) {
			prg8(nes, 0x6000, prgBank(s, s->r41x[0x12]));
		} else {
			wram8(nes);
		}
	}
	for (int i = 0; i < 8; i++) {
		chr1(nes, (uint16_t) (i << 10), chrPage(s, (uint16_t) (i << 10)));
	}
	if (s->r41[6] & 2) {
		int p = s->r41[6] & 1;
		mirrorPages(nes, p, p, p, p);
		for (int i = 8; i < 16; i++) {
			nes->chrWritable[i] = false;
		}
	} else if (s->r41[6] & 1) {
		mirrorPages(nes, 0, 0, 1, 1);
	} else {
		mirrorPages(nes, 0, 1, 0, 1);
	}
}

// One-page mode is for reads: name table writes still follow $4106 bit 0's mirroring
static void nametableWrite(struct NES* nes, uint16_t v, uint8_t value) {
	struct OneBus* s = OB;
	int page = s->r41[6] & 1 ? v >> 11 & 1 : v >> 10 & 1;
	nes->ppu.ntRam[page << 10 | (v & 0x3FF)] = value;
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

// A VT369's registers past the VT03's
static void vt369Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	if (address == 0x4024) {
		s->dmaLow = value;
	} else if (address >= 0x4800 && address <= 0x4FFF) {
		nes->cart.wram[0x2800 | (address & 0x7FF)] = value;
	} else if (address >= 0x410C && address <= 0x41FF) {
		s->r41x[address & 0xFF] = value;
		int alu = address >= 0x4130 && address <= 0x4137 ? address - 0x4130 : address >= 0x4138 && address <= 0x413D ? address - 0x4138 : -1;
		if (alu >= 0) {
			uint8_t* a = s->alu;
			a[alu] = value;
			if (alu == 5) {
				uint32_t product = (uint32_t) (a[0] | a[1] << 8) * (uint32_t) (a[4] | a[5] << 8);
				for (int i = 0; i < 4; i++) {
					a[i] = (uint8_t) (product >> 8 * i);
				}
			} else if (alu == 7 && (a[6] | a[7])) {
				uint32_t n = (uint32_t) a[0] | a[1] << 8 | a[2] << 16 | (uint32_t) a[3] << 24, d = a[6] | a[7] << 8;
				uint32_t quotient = n / d, remainder = n % d;
				for (int i = 0; i < 4; i++) {
					a[i] = (uint8_t) (quotient >> 8 * i);
				}
				a[4] = (uint8_t) remainder;
				a[5] = (uint8_t) (remainder >> 8);
			}
		}
		// $4169 switches a scrambling chip's opcode swap off (1) and on (0)
		if (address == 0x4169 && (nes->cpu.opcodeSwap & ~OPCODE_SWAP_OFF) && value <= 1) {
			nes->cpu.opcodeSwap = (uint8_t) ((nes->cpu.opcodeSwap & ~OPCODE_SWAP_OFF) | (value ? OPCODE_SWAP_OFF : 0));
		}
		if (address == 0x4112 || address == 0x411C) {
			onebusSync(nes);
		}
	}
}

static void onebusWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	if (address == 0x4034) {
		s->dma = value;
		return;
	}
	if (vt369(nes) && address < 0x6000 && !(address >= 0x4100 && address <= 0x410B)) {
		vt369Write(nes, address, value);
		return;
	}
	if (address >= 0x4100 && address <= 0x410B) {
		int reg = address & 0xF;
		if (reg >= 1 && reg <= 4) {
			timerWrite(nes, reg, value);
		} else {
			if ((reg == 7 || reg == 8) && scramble(nes) == 2) {
				reg ^= 0xF;
			}
			s->r41[reg] = value;
			onebusSync(nes);
		}
		return;
	}
	if (address < 0x8000 || (s->r41[0xB] & 8)) {
		return;
	}
	// MMC3's registers, onto the SoC's
	const uint8_t* targets = mmc3Order[scramble(nes)];
	bool odd = address & 1;
	switch (address & 0xE000) {
	case 0x8000:
		if (!odd) {
			s->r41[5] = value & ~0x20;
		} else if ((s->r41[5] & 7) < 6) {
			s->r20[targets[s->r41[5] & 7]] = value;
		} else {
			s->r41[((s->r41[5] & 7) == 6) != (scramble(nes) == 2) ? 7 : 8] = value;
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

// $2010-$201F, mirrored every $20; a VT369's take all of $2008-$3FFF, not mirrored
static bool onebusOwnsRegister(struct NES* nes, uint16_t address) {
	return vt369(nes) ? (address & 0x1FF8) != 0 : (address & 0x10) != 0;
}

// A VT369's name tables at $3000-$3FFF, as the PPU's $2000-$2FFF
static uint8_t* vt369Nametable(struct NES* nes, uint16_t address) {
	uint16_t v = 0x2000 | (address & 0xFFF);
	return &nes->chrPages[v >> 10][v & 0x3FF];
}

// $2010-$201F, which the PPU doesn't see, and a VT369's other registers
static void onebusRegisterWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	if (vt369(nes) && (address & 0x1FF8) && (address & 0x1FF0) != 0x0010) {
		if (address == 0x2008) {
			s->r2008 = value;
		} else if (address >= 0x2020 && address <= 0x2024) {
			s->r202x[address - 0x2020] = value;
		} else if (address >= 0x2040 && address <= 0x2049) {
			s->r204x[address - 0x2040] = value;
		} else if (address == 0x2050) {
			s->r2050 = value;
		} else if (address >= 0x3000) {
			nametableWrite(nes, 0x2000 | (address & 0xFFF), value);
		}
		return;
	}
	if (address & 0x10) {
		s->r20[register20(nes, address)] = value;
		onebusSync(nes);
	} else if ((address & 7) == 7 && (nes->ppu.v & 0x3F00) == 0x3F00) {
		int i = nes->ppu.v & 0xFF;
		s->palette[i < 0x20 && (i & 0x13) == 0x10 ? i & ~0x10 : i] = value;
	} else if ((address & 7) == 7 && (s->r41[6] & 2) && (nes->ppu.v & 0x3FFF) >= 0x2000) {
		nametableWrite(nes, nes->ppu.v, value);
	}
}

// $4014 with $4034 set: 16 to 256 bytes from anywhere in a page, to OAM or VRAM, all at once as MAME has
// it (VRAM through the CPU's cycles would run past vblank). NTSC chips writing the palette skip the
// first byte unless $2011 bit 7 is set
static bool onebusDma(struct NES* nes, uint8_t page) {
	struct OneBus* s = OB;
	if (!s->dma) {
		return false;
	}
	struct Ppu* ppu = &nes->ppu;
	static const int lengths[8] = { 256, 256, 256, 256, 16, 32, 64, 128 };
	int length = lengths[s->dma >> 1 & 7];
	uint16_t from = (uint16_t) (page << 8 | (s->dma & 0xF0));
	// A VT369 in its fast mode ($411C bit 7): 2-256 bytes from $4024's low byte
	if (vt369(nes) && (s->r41x[0x1C] & 0x80)) {
		length = 1 << ((s->dma >> 1 & 7) ? (s->dma >> 1 & 7) : 8);
		from = (uint16_t) (page << 8 | s->dmaLow);
	}
	bool vram = s->dma & 1;
	if (vram && nes->region == REGION_NTSC && !vt09(nes) && (ppu->v & 0x3F00) == 0x3F00 && !(s->r20[1] & 0x80)) {
		length--;
		from++;
	}
	nesPpuSync(nes);
	for (int i = 0; i < length; i++) {
		nes->cpu.addressBus = (uint16_t) (from + i);
		uint8_t value = busRead(nes, nes->cpu.addressBus);
		if (!vram) {
			ppu->oam[ppu->oamAddr++] = value;
			continue;
		}
		uint16_t v = ppu->v & 0x3FFF;
		if (v >= 0x3F00) {
			ppu->palette[v & ((v & 3) == 0 ? 0x0F : 0x1F)] = value & 0x3F;
			int p = v & 0xFF;
			s->palette[p < 0x20 && (p & 0x13) == 0x10 ? p & ~0x10 : p] = value;
		} else if (v >= 0x2000 && (s->r41[6] & 2)) {
			nametableWrite(nes, v, value);
		} else if (nes->chrWritable[v >> 10] && nes->chrPages[v >> 10]) {
			nes->chrPages[v >> 10][v & 0x3FF] = value;
		}
		ppu->v = (ppu->v + (ppu->increment32 ? 32 : 1)) & 0x7FFF;
	}
	return true;
}

// A VT369's registers past the VT03's, as MAME has them: the multiplier and divider, the sound RAM,
// latches read back, ports with nothing on them, $415C (a menu waits for its top bits), $418A
// (random), the serial port ready
static uint8_t vt369Read(struct NES* nes, uint16_t address) {
	struct OneBus* s = OB;
	if (address >= 0x4800 && address <= 0x4FFF) {
		return nes->cart.wram[0x2800 | (address & 0x7FF)];
	}
	if (address >= 0x4130 && address <= 0x413D) {
		int alu = address <= 0x4137 ? address - 0x4130 : address - 0x4138;
		return alu < 6 ? s->alu[alu] : 0;
	}
	switch (address) {
	case 0x411F: case 0x4144: case 0x4145: case 0x4146: case 0x4147: case 0x414C: case 0x414D: case 0x414E:
	case 0x414F: case 0x4155: case 0x4156: case 0x4157: case 0x415A: case 0x415B:
		return s->r41x[address & 0xFF];
	case 0x414A: case 0x414B: case 0x4152: case 0x4153:
		return 0xFF;
	case 0x415C:
		return 0xF0;
	case 0x418A:
		return inputNoise(nes);
	case 0x4199:
		return 0x02;
	}
	if (address >= 0x41E4 && address <= 0x41EB) {
		return s->r41x[address & 0xFF];
	}
	if (address >= 0x41B0 && address <= 0x41BF) {
		return address == 0x41B7 ? 0x04 : 0;
	}
	return nes->cpu.openBus;
}

// $4100-$410B read back; $4119 has the region (bit 3 PAL, bit 4 50 Hz)
static uint8_t onebusRead(struct NES* nes, uint16_t address) {
	if (address >= 0x4100 && address <= 0x410B) {
		return OB->r41[address & 0xF];
	}
	if (address == 0x4119) {
		return nes->region == REGION_NTSC ? 0 : 0x18;
	}
	// Motion sensors on the last two extra inputs
	if (address == 0x410F && nes->input.expansion == EXPANSION_VT_MOTION) {
		return inputNoise(nes);
	}
	return vt369(nes) ? vt369Read(nes, address) : nes->cpu.openBus;
}

static uint8_t onebusRegisterRead(struct NES* nes, uint16_t address) {
	struct OneBus* s = OB;
	if (vt369(nes) && (address & 0x1FF0) != 0x0010) {
		if (address == 0x2008) {
			return s->r2008;
		}
		if (address >= 0x2020 && address <= 0x2024) {
			return s->r202x[address - 0x2020];
		}
		return address >= 0x3000 ? *vt369Nametable(nes, address) : nes->cpu.openBus;
	}
	return s->r20[register20(nes, address)];
}

// The timer counts at dot 0 of lines 1-224, as each of lines 0-223 ends
static int onebusIrqQuietDots(struct NES* nes) {
	struct OneBus* s = OB;
	if (!s->running || !s->irqOn || (nes->cpu.irqLine & IRQ_MAPPER)) {
		return 1 << 20;
	}
	int const line = nes->ppu.scanline, dot = nes->ppu.dot;
	int const pre = nes->region == REGION_NTSC ? 261 : 311;
	int first = line + 1, toFirst = 341 - dot;
	if (line >= 0xE0) {
		first = 1;
		toFirst += (pre - line + 1) * 341;
	}
	int target = first + (s->timer >= 0 ? s->timer : 0);
	target = target <= 0xE0 ? target : 0xE1;
	int const quiet = toFirst + (target - first) * 341 - 2;
	return quiet > 0 ? quiet : 0;
}

static void onebusScanline(struct NES* nes, int line) {
	struct OneBus* s = OB;
	bool shown = nes->ppu.showBg || nes->ppu.showSprites;
	if (s->running && line >= 1 && line <= 0xE0 && --s->timer < 0 && s->irqOn && shown) {
		nesSetIrq(nes, IRQ_MAPPER, true);
	}
	if ((s->r20[0] & 0x9E) && line > 0 && s->lineAt == line - 1) {
		vtLine(nes, s, line - 1);
	}
	// v has this line's first two tiles fetched already
	uint16_t v = nes->ppu.v;
	for (int i = 0; i < 2; i++) {
		v = (v & 0x1F) ? v - 1 : (v | 0x1F) ^ 0x400;
	}
	s->lineV = v;
	s->lineX = nes->ppu.fineX;
	s->lineAt = shown ? (int16_t) line : -1;
}

static void onebusReset(struct NES* nes, bool hard) {
	struct OneBus* s = OB;
	// The chip's own SDK sample reads RAM it never wrote, expecting it zero (as MAME starts it)
	if (hard) {
		memset(nes->ram, 0, sizeof(nes->ram));
		if (nes->cart.wramSize >= 0x3000) {
			memset(nes->cart.wram + 0x2000, 0, nes->cart.wramSize >= 0x4000 ? 0x1000 : 0x800);
		}
	}
	memset(s, 0, sizeof(*s));
	nes->ram4k = vt09(nes) && nes->cart.wramSize >= 0x3000;
	nes->internalRom = vt369(nes) && nes->cart.wramSize >= 0x4000;
	if (nes->internalRom) {
		if (nes->cart.misc && nes->cart.miscSize >= 0x1000) {
			memcpy(nes->cart.wram + 0x3000, nes->cart.misc, 0x1000);
		} else {
			memset(nes->cart.wram + 0x3000, 0, 0x1000);
		}
		// A scrambling chip starts with its opcode swap on
		nes->cpu.opcodeSwap &= (uint8_t) ~OPCODE_SWAP_OFF;
	}
	s->r41[8] = 1;
	s->r41[9] = 2;
	s->lineAt = -1;
	nesSetIrq(nes, IRQ_MAPPER, false);
	wram8(nes);
	nes->readHooks |= 1 << 4;
	onebusSync(nes);
}

static bool onebusLoaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = { STATE_BOOL(struct OneBus, running), STATE_BOOL(struct OneBus, irqOn) };
	stateBools(OB, bools, sizeof(bools) / sizeof(bools[0]));
	return true;
}

const struct Board boardOneBus = {
	.name = "OneBus", .reset = onebusReset, .write = onebusWrite, .read = onebusRead, .sync = onebusSync, .loaded = onebusLoaded,
	.registerWrite = onebusRegisterWrite, .registerRead = onebusRegisterRead, .ownsRegister = onebusOwnsRegister,
	.scanline = onebusScanline, .irqQuietDots = onebusIrqQuietDots, .scanlineBlank = true, .spriteDma = onebusDma,
	.stateSize = sizeof(struct OneBus),
};
