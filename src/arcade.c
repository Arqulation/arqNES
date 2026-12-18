/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade.h"
#include "nes.h"

#include <stdlib.h>
#include <string.h>

// MAME's VS. System, PlayChoice-10 and V.R. Technology OneBus sets: each set's chips, found by CRC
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

// A set's controls and opcode swap, and its flash's wiring: 1 a 16-bit flash's data lines in another
// order, each word's bytes swapped and each nibble's bits reversed
struct ArcadeVariant {
	const char* name;
	int controls;
	uint8_t opcodeSwap, flashWiring;
};

static uint8_t nibblesReversed(uint8_t b) {
	return (uint8_t) ((b & 0x11) << 3 | (b & 0x22) << 1 | (b & 0x44) >> 1 | (b & 0x88) >> 3);
}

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

// How many of a set's pieces these chips have
static int found(const struct ArcadeSet* set, const struct ArcadePiece* pieces, const struct ArcadeChip* chips, int count) {
	int n = 0;
	for (int i = 0; i < set->count; i++) {
		n += findChip(chips, count, pieces[set->first + i].crc) != NULL;
	}
	return n;
}

uint8_t* arcadeBuild(const struct ArcadeChip* chips, int count, const char* name,
	const struct ArcadeChip* (*parentChips)(const char* set, int* count), size_t* imageSize, struct ArcadeSetup* setup) {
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
	if (found(set, pieces, chips, count) < set->count && set->parent && parentChips) {
		parent = parentChips(set->parent, &parentCount);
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
		if (!chip || p->from + p->size > chip->size) {
			free(image);
			return NULL;
		}
		if (variant && variant->flashWiring == 1 && p->crc == pieces[set->first].crc) {
			for (uint32_t b = 0; b + 1 < p->size; b += 2) {
				image[16 + p->to + b] = nibblesReversed(chip->data[p->from + b + 1]);
				image[16 + p->to + b + 1] = nibblesReversed(chip->data[p->from + b]);
			}
		} else {
			memcpy(image + 16 + p->to, chip->data + p->from, p->size);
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
