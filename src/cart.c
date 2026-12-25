/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

// iNES and NES 2.0 images: the header names the board, the ROM sizes, RAM and the region.

static uint32_t nes2Size(uint8_t lo, uint8_t hiNibble, uint32_t unit) {
	if (hiNibble == 0xF) {
		// Exponent-multiplier form (from 4 GB up, as 4 GB: too big for any cartridge)
		uint64_t const size = ((uint64_t) 1 << ((lo >> 2) & 31)) * (uint64_t) ((lo & 3) * 2 + 1);
		return (lo >> 2) >= 32 || size > UINT32_MAX ? UINT32_MAX : (uint32_t) size;
	}
	return ((hiNibble << 8) | lo) * unit;
}

static uint32_t shiftSize(uint8_t shift) {
	return shift ? 64u << shift : 0;
}

// Old headers known to be wrong, by the CRC-32 of PRG and CHR ROM: arqNES's, then FCEUmm's list
struct HeaderFix {
	uint32_t crc;
	int mapper, submapper, mirroring, battery, prgRam, chrRam, region, extra;
};

#define DEFAULT (-1)
#define NOEXTRA (-1)
#define MI_H 0
#define MI_V 1
#define MI_4 2
#define DFAULT8 8
#define PAL 1
#define MULTI 2
#define DENDY 3
static const struct HeaderFix headerFixes[] = {
	// A UxROM conversion headed as MMC1
	{ 0x32adca1d,    2, DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// Translations of a 24C01 game headed as 16, whose 24C02 it can't talk to
	{ 0xcec78d89,  159, DEFAULT, DEFAULT, 1,       0x10,    DEFAULT, DEFAULT, NOEXTRA },
	{ 0xfe6c086f,  159, DEFAULT, DEFAULT, 1,       0x10,    DEFAULT, DEFAULT, NOEXTRA },
	// Namco 163 boards by how loud their sound is against the 2A03 (NESdev's mapper 19 submappers: 3 is
	// 11-13 dB louder, 4 16-17 dB, 5 18-19.5 dB; 2 has none), for dumps with old headers
	// A 1990 first-person RPG (v1.03 and v1.04 translations, Rev 1, original)
	{ 0x9946973c,   19, 3,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0x1e9fc80b,   19, 3,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0x10c9a789,   19, 3,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0x96773f32,   19, 3,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// A 1988 racing game (English translation)
	{ 0x5746a461,   19, 3,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// A 1989 side-scrolling action game (Japan, World)
	{ 0x9edbe2e2,   19, 4,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0x6daca23a,   19, 4,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// A 1988 adventure game (original, English translation)
	{ 0xef7996bf,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0xa3903233,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// A 1988 fantasy strategy game (original, a 2020 collection)
	{ 0x369da42d,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0x35e2518a,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// A 1989 platformer (Japan, World, English translation)
	{ 0x35d8c961,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0x002c8bf8,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0x3c38637d,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// A 1988 action game (original, a 2020 collection, Virtual Console)
	{ 0xc811dc7a,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0x87e00045,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0xeb190367,   19, 5,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// Namco's 1987 film tie-in, a side-scrolling action game: no expansion sound
	{ 0xca69751b,   19, 2,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	// Two translations of a Namco 175 game, headed as a Namco 163 (the original's header, and a newer
	// one of the first translation, say 210.1)
	{ 0x1696354c,  210, 1,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
	{ 0xd3f8b587,  210, 1,       DEFAULT, DEFAULT, DEFAULT, DEFAULT, DEFAULT, NOEXTRA },
#include "fceu/ines-correct.h"
};
#undef PAL

// Solder pad or DIP switch settings known for particular dumps, from what FCEUmm set for them
static const struct {
	uint32_t crc;
	int jumper;
} jumperSettings[] = {
	{ 0x390373DA, 1 },
	{ 0x797EB9FB, 1 },
	{ 0xC620471C, 1 },
	{ 0xC5FAFE2C, 1 },
};

// Re-releases whose emulators trap illegal opcodes put in place of instructions: the instruction
// bytes the cartridge has there, by CRC-32 of PRG and CHR ROM and offset in PRG ROM
static const struct {
	uint32_t crc, offset;
	uint8_t value;
} hookFixes[] = {
	// A Wii U release
	{ 0x599b6378, 0x1098b, 0x20 }, { 0x599b6378, 0x1c203, 0xad }, { 0x599b6378, 0x1c208, 0xad },
	{ 0x599b6378, 0x1d7be, 0xad }, { 0x599b6378, 0x1d7e7, 0x8d }, { 0x599b6378, 0x1d96c, 0x20 },
	{ 0x599b6378, 0x1d972, 0xa9 }, { 0x599b6378, 0x1f77d, 0x60 }, { 0x599b6378, 0x1f782, 0x60 },
	// The same game's Wii release
	{ 0x8face947, 0x1098b, 0x20 }, { 0x8face947, 0x1c203, 0xad }, { 0x8face947, 0x1c208, 0xad },
	{ 0x8face947, 0x1d96c, 0x20 }, { 0x8face947, 0x1d972, 0xa9 }, { 0x8face947, 0x1f77d, 0x60 },
	{ 0x8face947, 0x1f782, 0x60 },
	// A Virtual Console release
	{ 0x089b6cce, 0x0104b, 0xa9 }, { 0x089b6cce, 0x01057, 0x60 }, { 0x089b6cce, 0x3e650, 0xa2 },
	{ 0x089b6cce, 0x3e69c, 0x60 },
	// Three releases on a collection, one with a delay loop taken out
	{ 0xa55f66d7, 0x1fec9, 0xe8 },
	{ 0x5ec886a4, 0x3c130, 0x8d }, { 0x5ec886a4, 0x3c161, 0xa5 },
	{ 0xf540474e, 0x3c123, 0xa5 }, { 0xf540474e, 0x3dcaa, 0x8d }, { 0xf540474e, 0x3c7ba, 0x88 },
	{ 0xf540474e, 0x3c7bb, 0xd0 }, { 0xf540474e, 0x3c7bc, 0xfd }, { 0xf540474e, 0x3c7bd, 0xca },
	{ 0xf540474e, 0x3c7be, 0xd0 }, { 0xf540474e, 0x3c7bf, 0xfa },
};

static int knownJumper(uint32_t crc) {
	for (size_t i = 0; i < sizeof(jumperSettings) / sizeof(jumperSettings[0]); i++) {
		if (jumperSettings[i].crc == crc) {
			return jumperSettings[i].jumper;
		}
	}
	return -1;
}

// NES 2.0 headers known to name the wrong board
static void fixNes2Header(struct Cart* cart, uint32_t crc) {
	// A hack on MMC3, under the header of the multicart board it doesn't start on; its author's other
	// header says MMC3
	if (crc == 0x5df2d028 && cart->mapper == 268) {
		cart->mapper = 4;
		cart->submapper = 0;
	}
	// Two games on MMC3 with 1 MB of PRG, under the header of the FK23C: they start by picking its PRG mode
	// 7, which that board doesn't have
	if ((crc == 0xc326a098 || crc == 0x80ca9faf) && cart->mapper == 176) {
		cart->mapper = 4;
		cart->submapper = 0;
	}
}

// Dumps made for emulators. Three translations for Nanjing's board have the 32 KB banks its wiring swaps
// already swapped, as emulators without that wiring need; their headers match the originals'
static bool madeForEmulators(uint32_t crc) {
	static const uint32_t dumps[] = { 0x4303ce52, 0x49f417f1, 0x63c41f82 };
	for (size_t i = 0; i < sizeof(dumps) / sizeof(dumps[0]); i++) {
		if (dumps[i] == crc) {
			return true;
		}
	}
	return false;
}

static uint32_t ramSize(int shift) {
	return shift ? 64u << shift : 0;
}

// The CRC-32 of PRG and CHR ROM as the file has them, which the lists below go by
static uint32_t dumpCrc(const struct Cart* cart, const uint8_t* rom, size_t size) {
	uint32_t prg = cart->prgSize < size ? cart->prgSize : size;
	uint32_t chr = cart->chrRam ? 0 : cart->chrSize;
	chr = prg + chr <= size ? chr : size - prg;
	return crc32(crc32(0, rom, prg), rom + prg, chr);
}

static void fixHeader(struct Cart* cart, uint32_t crc) {
	const struct HeaderFix* f = headerFixes;
	while (f->crc && f->crc != crc) {
		f++;
	}
	if (f->crc) {
		if (f->mapper >= 0) {
			cart->mapper = f->mapper & 0xFFF;
		}
		if (f->submapper >= 0) {
			cart->submapper = f->submapper;
			cart->nes2 = true;
		}
		if (f->mirroring == DFAULT8) {
			if (cart->mirroring == MIRROR_FOUR) {
				cart->mirroring = MIRROR_HORIZONTAL;
			}
		} else if (f->mirroring >= 0x10) {
			cart->mirroring = (f->mirroring & 1) ? MIRROR_SCREEN_B : MIRROR_SCREEN_A;
		} else if (f->mirroring >= 0) {
			static const enum Mirroring mirrorings[3] = { MIRROR_HORIZONTAL, MIRROR_VERTICAL, MIRROR_FOUR };
			cart->mirroring = mirrorings[f->mirroring & 3];
		}
		if (f->battery > 0) {
			cart->battery = true;
		}
		if (f->region == 1) {
			cart->region = REGION_PAL;
		} else if (f->region == DENDY) {
			cart->region = REGION_DENDY;
		}
		if (f->prgRam >= 0) {
			cart->nes2 = true;
			cart->wramSize = ramSize(f->prgRam & 0x0F) + ramSize(f->prgRam >> 4);
			cart->batterySize = ramSize(f->prgRam >> 4);
		}
		if (f->extra == 0x800 && !cart->chrRam) {
			cart->chrRam = true;
			cart->chrSize = 0x2000;
		}
		if (f->chrRam >= 0) {
			cart->nes2 = true;
			uint32_t chrRam = ramSize(f->chrRam & 0x0F) + ramSize(f->chrRam >> 4);
			if (cart->chrRam) {
				cart->chrSize = chrRam;
			} else {
				cart->vramSize = chrRam;
			}
		}
	}
	if ((cart->mapper == 118 || cart->mapper == 24 || cart->mapper == 26) && cart->mirroring == MIRROR_FOUR) {
		cart->mirroring = MIRROR_HORIZONTAL;
	}
	if (cart->battery && !cart->batterySize) {
		cart->batterySize = cart->wramSize ? cart->wramSize : 0x2000;
	}
}

// UNIF: chunks with a board name instead of a header, made into an NES 2.0 image by FCEUmm's list
// of boards
struct UnifBoard {
	const char* name;
	int mapper;
	uint8_t chrRamShift;
	bool fourScreen;
};

static const struct UnifBoard unifBoards[] = {
#include "fceu/unif-boards.inc"
};

static int hexDigit(uint8_t c) {
	return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// The chunks in order, repeated to fill size
static void gather(uint8_t* out, uint32_t size, const uint8_t* const* chunks, const uint32_t* sizes) {
	uint32_t total = 0;
	for (int i = 0; i < 16; i++) {
		if (chunks[i]) {
			memcpy(out + total, chunks[i], sizes[i]);
			total += sizes[i];
		}
	}
	for (uint32_t i = total; i < size; i++) {
		out[i] = out[i % total];
	}
}

static uint8_t* unifToNes(const uint8_t* data, size_t size, size_t* nesSize) {
	const uint8_t* prg[16] = { 0 };
	const uint8_t* chr[16] = { 0 };
	uint32_t prgSizes[16] = { 0 }, chrSizes[16] = { 0 };
	uint32_t prgTotal = 0, chrTotal = 0;
	char name[64] = "";
	int mirroring = -1, battery = 0, tv = 0;
	for (size_t i = 32; i + 8 <= size;) {
		const uint8_t* id = data + i;
		uint32_t length = id[4] | id[5] << 8 | id[6] << 16 | (uint32_t) id[7] << 24;
		const uint8_t* body = id + 8;
		if (length > size - i - 8) {
			break;
		}
		int n = hexDigit(id[3]);
		if (!memcmp(id, "MAPR", 4)) {
			size_t copy = length < sizeof(name) - 1 ? length : sizeof(name) - 1;
			memcpy(name, body, copy);
			name[copy] = 0;
		} else if (!memcmp(id, "PRG", 3) && n >= 0) {
			prg[n] = body;
			prgSizes[n] = length;
			prgTotal += length;
		} else if (!memcmp(id, "CHR", 3) && n >= 0) {
			chr[n] = body;
			chrSizes[n] = length;
			chrTotal += length;
		} else if (!memcmp(id, "MIRR", 4) && length) {
			mirroring = body[0];
		} else if (!memcmp(id, "BATR", 4) && length) {
			battery = body[0] != 0;
		} else if (!memcmp(id, "TVCI", 4) && length) {
			tv = body[0];
		}
		i += 8 + length;
	}
	const char* board = name;
	static const char* prefixes[] = { "NES-", "UNL-", "HVC-", "BTL-", "BMC-" };
	for (int i = 0; i < 5; i++) {
		if (!strncmp(board, prefixes[i], 4)) {
			board += 4;
			break;
		}
	}
	const struct UnifBoard* u = NULL;
	for (size_t i = 0; i < sizeof(unifBoards) / sizeof(unifBoards[0]); i++) {
		if (!strcmp(board, unifBoards[i].name)) {
			u = &unifBoards[i];
			break;
		}
	}
	if (!u || !prgTotal) {
		return NULL;
	}
	uint32_t prgBanks = (prgTotal + 0x3FFF) / 0x4000, chrBanks = (chrTotal + 0x1FFF) / 0x2000;
	*nesSize = 16 + prgBanks * 0x4000 + chrBanks * 0x2000;
	uint8_t* out = calloc(1, *nesSize);
	uint8_t* h = out;
	memcpy(h, "NES\x1A", 4);
	h[4] = prgBanks & 0xFF;
	h[5] = chrBanks & 0xFF;
	h[6] = (u->mapper & 0x0F) << 4 | battery << 1 | (mirroring == 1) | (mirroring == 4 || u->fourScreen) << 3;
	h[7] = (u->mapper & 0xF0) | 0x08;
	h[8] = u->mapper >> 8;
	h[9] = (prgBanks >> 8) | (chrBanks >> 8) << 4;
	h[10] = battery ? 0x70 : 0x07;
	h[11] = chrBanks ? 0 : u->chrRamShift;
	h[12] = tv == 1;
	gather(out + 16, prgBanks * 0x4000, prg, prgSizes);
	if (chrBanks) {
		gather(out + 16 + prgBanks * 0x4000, chrBanks * 0x2000, chr, chrSizes);
	}
	return out;
}

bool cartLoad(struct NES* nes, const uint8_t* data, size_t size) {
	struct Cart* cart = &nes->cart;
	if (size >= 32 && !memcmp(data, "UNIF", 4)) {
		size_t nesSize;
		uint8_t* image = unifToNes(data, size, &nesSize);
		bool loaded = image && cartLoad(nes, image, nesSize);
		free(image);
		return loaded;
	}
	if (fdsCartLoad(nes, data, size) || nsfCartLoad(nes, data, size)) {
		return true;
	}
	if (size < 16 || memcmp(data, "NES\x1A", 4)) {
		return false;
	}
	const uint8_t* h = data;
	memcpy(cart->header, h, 16);
	cart->battery = h[6] & 2;
	bool nes2 = (h[7] & 0x0C) == 0x08;
	cart->nes2 = nes2;
	cart->mapper = (h[6] >> 4) | (h[7] & 0xF0);
	cart->submapper = 0;
	if (nes2) {
		cart->mapper |= (h[8] & 0x0F) << 8;
		cart->submapper = h[8] >> 4;
		cart->prgSize = nes2Size(h[4], h[9] & 0x0F, 0x4000);
		cart->chrSize = nes2Size(h[5], h[9] >> 4, 0x2000);
		uint32_t prgRam = shiftSize(h[10] & 0x0F);
		uint32_t prgNvram = shiftSize(h[10] >> 4);
		uint32_t chrRam = shiftSize(h[11] & 0x0F);
		uint32_t chrNvram = shiftSize(h[11] >> 4);
		cart->wramSize = prgRam + prgNvram;
		cart->batterySize = prgNvram;
		if (!cart->chrSize) {
			cart->chrSize = chrRam + chrNvram;
			cart->chrRam = true;
		} else if (chrRam + chrNvram) {
			cart->vramSize = chrRam + chrNvram;
		}
		if (!cart->wramSize && cart->battery) {
			cart->wramSize = 0x2000;
		}
		cart->vs = (h[7] & 3) == 1;
		cart->playchoice = (h[7] & 3) == 2;
		// Byte 13 is a VS. System's PPU and hardware, or an extended console's type; a PlayChoice's means
		// nothing
		cart->vsPpu = cart->vs ? h[13] & 15 : 0;
		cart->vsHardware = cart->vs ? h[13] >> 4 : 0;
		switch (h[12] & 3) {
		case 1:
			cart->region = REGION_PAL;
			break;
		case 3:
			cart->region = REGION_DENDY;
			break;
		default:
			cart->region = REGION_NTSC;
			break;
		}
	} else {
		// Archaic headers: byte 7 on is junk, such as a dumper's name
		if (h[7] & 0x0C) {
			cart->mapper &= 0x0F;
		}
		cart->prgSize = h[4] * 0x4000;
		cart->chrSize = h[5] * 0x2000;
		cart->wramSize = 0x2000;
		cart->region = (h[9] & 1) ? REGION_PAL : REGION_NTSC;
		cart->vs = !(h[7] & 0x0C) && (h[7] & 1);
		cart->playchoice = !(h[7] & 0x0C) && (h[7] & 2);
		cart->vsPpu = 0;
		cart->vsHardware = 0;
		if (!cart->chrSize) {
			// CHR RAM: 8 KB, or as much as the boards with more have (sizes per FCEUmm)
			switch (cart->mapper) {
			case 13:
				cart->chrSize = 0x4000;
				break;
			case 6:
			case 28:
			case 29:
			case 30:
			case 45:
			case 96:
			case 513:
				cart->chrSize = 0x8000;
				break;
			case 176:
				cart->chrSize = 0x20000;
				break;
			case 268:
				cart->chrSize = 0x40000;
				break;
			default:
				cart->chrSize = 0x2000;
				break;
			}
			cart->chrRam = true;
		}
	}
	if (cart->battery && !cart->batterySize) {
		cart->batterySize = cart->wramSize ? cart->wramSize : 0x2000;
	}
	if (h[6] & 8) {
		cart->mirroring = MIRROR_FOUR;
	} else {
		cart->mirroring = (h[6] & 1) ? MIRROR_VERTICAL : MIRROR_HORIZONTAL;
	}

	// 171 once also meant J.Y.'s JY043, now 122; the keyboard famiclones 171 means now have CHR RAM
	if (cart->mapper == 171 && !cart->chrRam) {
		cart->mapper = 122;
	}

	size_t offset = 16;
	cart->hasTrainer = h[6] & 4;
	if (cart->hasTrainer) {
		if (size < offset + 512) {
			return false;
		}
		memcpy(cart->trainer, data + offset, 512);
		offset += 512;
	}
	// A NES 2.0 size can be more than any cartridge holds (the largest are some tens of MB)
	enum { MOST = 1 << 28 };
	if (!cart->prgSize || cart->prgSize > MOST || cart->chrSize > MOST || cart->wramSize > MOST || cart->vramSize > MOST) {
		return false;
	}
	uint32_t crc = dumpCrc(cart, data + offset, size > offset ? size - offset : 0);
	if (nes2) {
		fixNes2Header(cart, crc);
	} else {
		fixHeader(cart, crc);
	}
	cart->jumper = knownJumper(crc);
	cart->emulatorMade = madeForEmulators(crc);
	// The CPU maps PRG in 4 KB pages and the PPU CHR in 1 KB ones, and reads and writes anywhere in a
	// page: a NES 2.0 size that isn't whole pages (an exponent-multiplier size, or CHR RAM of 64 to 512
	// bytes) gets its last page whole, padded as a short image is
	uint32_t const prgFile = cart->prgSize, chrFile = cart->chrRam ? 0 : cart->chrSize;
	cart->prgSize = (cart->prgSize + 0xFFF) & ~0xFFFu;
	cart->chrSize = (cart->chrSize + 0x3FF) & ~0x3FFu;
	cart->vramSize = (cart->vramSize + 0x3FF) & ~0x3FFu;
	cart->wramSize = (cart->wramSize + 0xFFF) & ~0xFFFu;
	// A VT09, VT32 or VT369 one-chip NES (NES 2.0's extended console types 8-10) keeps its second 2 KB of
	// CPU RAM after the work RAM's 8 KB; a VT369 its sound RAM, internal ROM, extended palette, OAM's
	// second half and its sound CPU's RAM after that, and a board's EEPROM (byte 13's high nibble 10 or 11) last
	if (cart->mapper == 256 && nes2 && (h[7] & 3) == 3 && (h[13] & 0x0F) >= 8 && (h[13] & 0x0F) <= 10) {
		uint32_t need = (h[13] & 0x0F) != 10 ? 0x3000 : (h[13] >> 4 | 1) == 11 ? 0x8000 : 0x7000;
		cart->wramSize = cart->wramSize < need ? need : cart->wramSize;
	}
	// Rainbow (682) keeps its 8 KB of FPGA RAM, which both the CPU and the PPU reach, after the work RAM
	if (cart->mapper == 682) {
		cart->wramSize += 0x2000;
	}
	// Kaiser's KS-7030 reads its 128 KB of PRG ROM by address, not through pages
	if (cart->mapper == 347 && cart->prgSize < 0x20000) {
		cart->prgSize = 0x20000;
	}
	// Short images are padded with open-bus-like 0xFF rather than refused
	cart->prg = malloc(cart->prgSize);
	uint32_t chrAlloc = cart->chrSize ? cart->chrSize : 0x2000;
	// A one-chip NES's flash is both its PRG and its CHR: one copy serves both when the two are the same
	bool shared = cart->mapper == 256 && chrFile && chrFile == prgFile && cart->chrSize == cart->prgSize
		&& size > offset && size - offset >= (size_t) prgFile + chrFile;
	cart->chr = shared ? NULL : calloc(1, chrAlloc);
	if (!cart->prg || (!cart->chr && !shared)) {
		cartFree(nes);
		return false;
	}
	memset(cart->prg, 0xFF, cart->prgSize);
	size_t have = size > offset ? size - offset : 0;
	memcpy(cart->prg, data + offset, have < prgFile ? have : prgFile);
	for (size_t i = 0; i < sizeof(hookFixes) / sizeof(hookFixes[0]); i++) {
		if (hookFixes[i].crc == crc && hookFixes[i].offset < cart->prgSize) {
			cart->prg[hookFixes[i].offset] = hookFixes[i].value;
		}
	}
	offset += prgFile;

	if (!cart->chrRam) {
		have = size > offset ? size - offset : 0;
		if (shared && !memcmp(cart->prg, data + offset, chrFile)) {
			cart->chr = cart->prg;
		} else if (shared && !(cart->chr = malloc(chrFile))) {
			cartFree(nes);
			return false;
		}
		if (cart->chr != cart->prg) {
			memcpy(cart->chr, data + offset, have < chrFile ? have : chrFile);
		}
		offset += chrFile;
	} else {
		cart->chrSize = chrAlloc;
	}

	// NES 2.0 miscellaneous ROM: what's left after CHR ROM
	cart->misc = NULL;
	cart->miscSize = 0;
	cart->disk = NULL;
	cart->diskSides = 0;
	if (nes2 && (h[14] & 3) && size > offset) {
		cart->miscSize = size - offset;
		cart->misc = malloc(cart->miscSize);
		if (!cart->misc) {
			cartFree(nes);
			return false;
		}
		memcpy(cart->misc, data + offset, cart->miscSize);
	}

	// TQROM and Konami's QTa adapter have 8 KB of CHR RAM beside their ROM even when the header
	// doesn't say so (the QTa reads all 8 KB by address, whatever the header says)
	if ((!cart->vramSize && cart->mapper == 119) || (cart->vramSize < 0x2000 && cart->mapper == 547)) {
		cart->vramSize = 0x2000;
	}
	if (cart->vramSize) {
		cart->vram = calloc(1, cart->vramSize);
	}
	cart->wramStated = cart->battery || (cart->nes2 && cart->wramSize);
	if (cart->wramSize < 0x2000 && !nes2) {
		cart->wramSize = 0x2000;
	}
	// The CPU maps 4 KB pages, so smaller RAM is given a whole 8 KB
	if (cart->wramSize < 0x2000) {
		cart->wramSize = 0x2000;
	}
	cart->wram = calloc(1, cart->wramSize);
	if ((cart->vramSize && !cart->vram) || !cart->wram) {
		cartFree(nes);
		return false;
	}
	// Battery RAM no game has written yet: mostly 0s with a few 1s, two $FF in every 256 bytes. Games
	// check it and start a fresh save, and some of those checks pass by accident on a uniform fill: a
	// blank-or-not test reads all 1s as a save, a plain sum reads all 0s as one. Others never set up all
	// they keep here, and count on most of it being 0, or on some of it not being. What a real chip
	// powers up with varies. Most sparse fills of this kind start every game; this is one of them.
	if (cart->battery) {
		uint32_t const n = cart->batterySize < cart->wramSize ? cart->batterySize : cart->wramSize;
		for (uint32_t i = 0; i < n; i++) {
			cart->wram[i] = (i & 0xFF) == 110 || (i & 0xFF) == 188 ? 0xFF : 0x00;
		}
	}

	cart->prgCrc = crc32(0, cart->prg, cart->prgSize);
	return true;
}

void cartFree(struct NES* nes) {
	if (nes->cart.chr != nes->cart.prg) {
		free(nes->cart.chr);
	}
	free(nes->cart.prg);
	if (!nes->cart.wramBorrowed) {
		free(nes->cart.wram);
	}
	nes->cart.wramBorrowed = false;
	free(nes->cart.vram);
	free(nes->cart.misc);
	free(nes->cart.disk);
	nes->cart.prg = nes->cart.chr = nes->cart.wram = nes->cart.vram = nes->cart.misc = nes->cart.disk = NULL;
	nes->cart.miscSize = 0;
	nes->cart.diskSides = 0;
}
