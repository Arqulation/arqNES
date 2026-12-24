/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade.h"
#include "nes.h"

#include <stdlib.h>
#include <string.h>

// MAME's VS. System, PlayChoice-10, NES cabinet and V.R. Technology OneBus sets: each set's chips, found by CRC
// among its archive's (and its parent's), put together as an NES 2.0 image

struct ArcadePiece {
	uint32_t crc, from, size, to;
};

struct ArcadeSet {
	const char* name;
	const char* parent;
	uint8_t header[16];
	uint32_t size;
	uint16_t first, count;
};

// A set's controls and opcode swap, and its board's flash wiring (flashWirings, 0 straight)
struct ArcadeVariant {
	const char* name;
	int controls;
	uint8_t opcodeSwap, flashWiring;
};

// How a board wires its flash: the flash address pin each moved CPU address line reaches, and the
// flash data bit each CPU data line reaches (an 8-bit flash's bits as two bytes of a word)
static const struct {
	uint8_t address[10][2];
	uint8_t data[16];
} flashWirings[] = {
	{ { { 0 } }, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 } },
	{ { { 0 } }, { 11, 10, 9, 8, 15, 14, 13, 12, 3, 2, 1, 0, 7, 6, 5, 4 } },
	{ { { 0 } }, { 0, 9, 10, 3, 4, 5, 6, 7, 8, 1, 2, 11, 12, 13, 14, 15 } },
	{ { { 12, 13 }, { 13, 12 }, { 14, 15 }, { 15, 14 } }, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 } },
	{ { { 12, 13 }, { 13, 12 }, { 14, 15 }, { 15, 14 }, { 19, 22 }, { 22, 19 }, { 9, 10 }, { 10, 9 }, { 3, 4 }, { 4, 3 } },
		{ 0, 1, 10, 11, 4, 12, 13, 7, 8, 9, 2, 3, 5, 6, 14, 15 } },
	{ { { 12, 13 }, { 13, 12 }, { 14, 15 }, { 15, 14 }, { 10, 11 }, { 11, 10 }, { 2, 3 }, { 3, 2 } },
		{ 0, 8, 9, 11, 12, 5, 6, 14, 1, 2, 10, 3, 4, 13, 7, 15 } },
	{ { { 0 } }, { 9, 8, 10, 11, 12, 13, 14, 15, 1, 0, 2, 3, 4, 5, 6, 7 } },
	{ { { 0 } }, { 4, 6, 5, 7, 0, 2, 1, 3, 12, 14, 13, 15, 8, 10, 9, 11 } },
	{ { { 7, 14 }, { 14, 7 }, { 9, 13 }, { 13, 8 }, { 8, 9 }, { 10, 12 }, { 12, 10 } },
		{ 0, 2, 1, 3, 5, 4, 6, 7, 8, 10, 9, 11, 13, 12, 14, 15 } },
	{ { { 0 } }, { 0, 1, 10, 3, 4, 5, 6, 7, 8, 9, 2, 11, 12, 13, 14, 15 } },
	{ { { 0 } }, { 0, 10, 9, 3, 4, 5, 6, 7, 8, 2, 1, 11, 12, 13, 14, 15 } },
	{ { { 6, 8 }, { 8, 6 }, { 1, 7 }, { 7, 1 }, { 3, 5 }, { 5, 3 } }, { 3, 9, 2, 0, 4, 5, 6, 7, 8, 1, 10, 11, 12, 13, 14, 15 } },
};

static void wireFlash(int wiring, uint8_t* to, const uint8_t* from, uint32_t size) {
	uint16_t low[256] = { 0 }, high[256] = { 0 };
	for (int v = 0; v < 256; v++) {
		for (int bit = 0; bit < 16; bit++) {
			int source = flashWirings[wiring].data[bit];
			uint16_t* table = source < 8 ? low : high;
			table[v] |= (uint16_t) (((v >> (source & 7)) & 1) << bit);
		}
	}
	uint32_t moved = 0;
	for (int i = 0; i < 10 && flashWirings[wiring].address[i][0]; i++) {
		moved |= 1u << flashWirings[wiring].address[i][0];
	}
	for (uint32_t b = 0; b + 1 < size; b += 2) {
		uint32_t at = b & ~moved;
		for (int i = 0; i < 10 && flashWirings[wiring].address[i][0]; i++) {
			at |= (b >> flashWirings[wiring].address[i][1] & 1) << flashWirings[wiring].address[i][0];
		}
		uint16_t word = (uint16_t) (low[from[b]] | high[from[b + 1]]);
		to[at] = (uint8_t) word;
		to[at + 1] = (uint8_t) (word >> 8);
	}
}

// Boards that wire their ROMs' address and data lines out of order (after MAME's multigam.cpp): the ROM
// address bit each CPU or PPU address bit reaches, and the ROM data bit each data bit comes from
static uint32_t swapBits(uint32_t value, const uint8_t* from, int count) {
	uint32_t out = value >> count << count;
	for (int i = 0; i < count; i++) {
		out |= ((value >> from[i]) & 1) << i;
	}
	return out;
}

static bool rewire(uint8_t* rom, uint32_t size, const uint8_t* address, int addressBits, const uint8_t* data) {
	uint8_t* chip = malloc(size);
	if (!chip) {
		return false;
	}
	memcpy(chip, rom, size);
	for (uint32_t i = 0; i < size; i++) {
		uint8_t const value = chip[swapBits(i, address, addressBits)];
		rom[i] = data ? (uint8_t) swapBits(value, data, 8) : value;
	}
	free(chip);
	return true;
}

static bool unscramble(const char* set, uint8_t* prg, uint32_t prgSize, uint8_t* chr, uint32_t chrSize) {
	if (!strcmp(set, "multigm2") || !strcmp(set, "multigm3")) {
		// Each half of a PRG byte is kept as its nines' complement
		for (uint32_t i = 0; i < prgSize; i++) {
			prg[i] = (uint8_t) (((9 - prg[i]) & 0x0F) | ((9 - (prg[i] >> 4)) & 0x0F) << 4);
		}
	} else if (!strcmp(set, "multigmt")) {
		static const uint8_t prgAddress[13] = { 0, 1, 2, 3, 4, 5, 6, 7, 9, 10, 12, 11, 8 };
		static const uint8_t chrAddress[17] = { 0, 2, 4, 6, 7, 5, 3, 1, 9, 8, 14, 13, 12, 10, 11, 16, 15 };
		static const uint8_t chrData[8] = { 0, 6, 1, 5, 2, 3, 7, 4 };
		return rewire(prg, prgSize, prgAddress, 13, NULL) && rewire(chr, chrSize, chrAddress, 17, chrData);
	}
	return true;
}

// Stands in for a protection chip nobody has dumped: 256 bytes of code its console's menu copies to $0701
// and calls. Written for arqNES from what the calls need; nothing in it is the chip's
static const uint8_t standIn[256] = {
	// $0706: the answer to A, left at $0700
	[0x05] = 0xA2, 0x02, 0xDD, 0x21, 0x07, 0xF0, 0x03, 0xCA, 0x10, 0xF8, 0xBD, 0x24, 0x07, 0x8D, 0x00, 0x07, 0x60,
	// The three questions and answers: $410B (MMC1 mode, 128 KB), $201A (its 16 KB of patterns at $20000)
	// and $412D
	[0x20] = 0x2D, 0xD2, 0x77, 0xA2, 0x85, 0xCC,
	// $072B and $0743: $4016 written and read. $072F: a command with no answer
	[0x2A] = 0x8D, 0x16, 0x40, 0x60, 0x60,
	[0x42] = 0xAD, 0x16, 0x40, 0x60,
	// $07D9: the answer
	[0xD8] = 0xAD, 0x00, 0x07, 0x60,
};
// The same for a chip on two boards' I2C bus, 60 bytes for $0106: writes of $2001 and $2000, reads of $4017
// and $4016, writes of $2005, $2003 and $2006, and a wait. One console's flash has a copy of the chip's own
// code past its menu's, laid out as the calls are
static const uint8_t standIn70[256] = {
	[0x00] = 0x8D, 0x01, 0x20, 0x60,
	[0x0F] = 0x8D, 0x00, 0x20, 0x60,
	[0x1C] = 0xAD, 0x17, 0x40, 0x60,
	[0x20] = 0xAD, 0x16, 0x40, 0x60,
	[0x24] = 0x8D, 0x05, 0x20, 0x60,
	[0x28] = 0x8D, 0x03, 0x20, 0x60,
	[0x2C] = 0x8D, 0x06, 0x20, 0x60,
	[0x31] = 0x60,
};
static const struct ArcadeChip builtInChips[] = {
	{ .crc = 0x2E947780, .data = standIn, .size = sizeof(standIn) },
	{ .crc = 0xFFDFF46E, .data = standIn70, .size = sizeof(standIn70) },
};

#include "arcade-sets.inc"
#include "vt-sets.inc"

// Both tables, each set with its own pieces
static const struct {
	const struct ArcadeSet* sets;
	size_t count;
	const struct ArcadePiece* pieces;
} tables[] = {
	{ arcadeSets, sizeof(arcadeSets) / sizeof(arcadeSets[0]), arcadePieces },
	{ vtSets, sizeof(vtSets) / sizeof(vtSets[0]), vtPieces },
};

static const struct ArcadeChip* findChip(const struct ArcadeChip* chips, int count, uint32_t crc) {
	for (int i = 0; i < count; i++) {
		if (chips[i].crc == crc) {
			return &chips[i];
		}
	}
	return NULL;
}

static bool findPiece(const struct ArcadeSet* set, const struct ArcadePiece* pieces, uint32_t crc) {
	for (int i = 0; i < set->count; i++) {
		if (pieces[set->first + i].crc == crc) {
			return true;
		}
	}
	return false;
}

// How many of a set's pieces these chips have
static int found(const struct ArcadeSet* set, const struct ArcadePiece* pieces, const struct ArcadeChip* chips, int count) {
	int n = 0;
	for (int i = 0; i < set->count; i++) {
		n += findChip(chips, count, pieces[set->first + i].crc) != NULL;
	}
	return n;
}

// A piece neither the set's files nor its parent's have, from another set's files that list it: one
// chip dumped once, as a VT369's internal ROM, kept in each set that has it
static const struct ArcadeChip* otherSetChip(uint32_t crc, const struct ArcadeSet* own,
	const struct ArcadeChip* (*setChips)(const char* set, int* count)) {
	for (size_t t = 0; setChips && t < sizeof(tables) / sizeof(tables[0]); t++) {
		for (size_t i = 0; i < tables[t].count; i++) {
			const struct ArcadeSet* s = &tables[t].sets[i];
			if (s == own || (own->parent && !strcmp(s->name, own->parent)) ||
				!findPiece(s, tables[t].pieces, crc)) {
				continue;
			}
			int n = 0;
			const struct ArcadeChip* chips = setChips(s->name, &n);
			const struct ArcadeChip* chip = findChip(chips, n, crc);
			if (chip) {
				return chip;
			}
		}
	}
	return NULL;
}

uint8_t* arcadeBuild(const struct ArcadeChip* chips, int count, const char* name,
	const struct ArcadeChip* (*setChips)(const char* set, int* count), size_t* imageSize, struct ArcadeSetup* setup) {
	// The set by its name, else the one most of whose chips are here
	const struct ArcadeSet* set = NULL;
	const struct ArcadePiece* pieces = NULL;
	int best = 0;
	for (size_t t = 0; t < sizeof(tables) / sizeof(tables[0]); t++) {
		for (size_t i = 0; i < tables[t].count; i++) {
			const struct ArcadeSet* s = &tables[t].sets[i];
			if (name && !strcmp(name, s->name)) {
				set = s;
				pieces = tables[t].pieces;
				best = INT32_MAX;
				break;
			}
			int n = found(s, tables[t].pieces, chips, count);
			if (n > best) {
				best = n;
				set = s;
				pieces = tables[t].pieces;
			}
		}
		if (best == INT32_MAX) {
			break;
		}
	}
	if (!set) {
		return NULL;
	}
	const struct ArcadeChip* parent = NULL;
	int parentCount = 0;
	if (found(set, pieces, chips, count) < set->count && set->parent && setChips) {
		parent = setChips(set->parent, &parentCount);
	}
	const struct ArcadeVariant* variant = NULL;
	for (size_t i = 0; pieces == vtPieces && i < sizeof(vtVariants) / sizeof(vtVariants[0]); i++) {
		variant = strcmp(set->name, vtVariants[i].name) ? variant : &vtVariants[i];
	}
	uint8_t* image = calloc(1, 16 + set->size);
	for (int i = 0; image && i < set->count; i++) {
		const struct ArcadePiece* p = &pieces[set->first + i];
		const struct ArcadeChip* chip = findChip(chips, count, p->crc);
		chip = chip ? chip : findChip(parent, parentCount, p->crc);
		chip = chip ? chip : findChip(builtInChips, sizeof(builtInChips) / sizeof(builtInChips[0]), p->crc);
		chip = chip ? chip : otherSetChip(p->crc, set, setChips);
		if (!chip || p->from + p->size > chip->size) {
			free(image);
			return NULL;
		}
		if (variant && variant->flashWiring && p->crc == pieces[set->first].crc) {
			wireFlash(variant->flashWiring, image + 16 + p->to, chip->data + p->from, p->size);
		} else {
			memcpy(image + 16 + p->to, chip->data + p->from, p->size);
		}
	}
	if (image && pieces == arcadePieces) {
		uint32_t const prgSize = (set->header[4] | (set->header[9] & 15) << 8) * 0x4000u;
		if (!unscramble(set->name, image + 16, prgSize, image + 16 + prgSize, set->size - prgSize)) {
			free(image);
			return NULL;
		}
	}
	if (image) {
		memcpy(image, set->header, 16);
		*imageSize = 16 + set->size;
		setup->controls = variant ? variant->controls : pieces == vtPieces ? ARCADE_BUILT_IN_PADS : ARCADE_PADS;
		setup->opcodeSwap = variant ? variant->opcodeSwap : OPCODE_SWAP_NONE;
	}
	return image;
}
