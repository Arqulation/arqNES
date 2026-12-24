/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stddef.h>
#include <stdint.h>

// A chip from a set's archive: its CRC and contents
struct ArcadeChip {
	uint32_t crc;
	const uint8_t* data;
	size_t size;
};

// What a set is played with: controllers, a plug-and-play set's own pads (reporting 0 after their 8
// buttons, as MAME's VT sets do; one with Up and Down where A and B report), its other controls, a
// keypad read as a Family BASIC keyboard, a drawing pad with a text LCD, or pads with the d-pad wired a
// quarter turn round, for a picture drawn that way
enum { ARCADE_PADS, ARCADE_BUILT_IN_PADS, ARCADE_SENSOR, ARCADE_PINBALL, ARCADE_MAHJONG, ARCADE_MOTION, ARCADE_BUTTONS,
	ARCADE_SWITCHES, ARCADE_UP_DOWN_FIRST, ARCADE_KEYPAD, ARCADE_DRAWING, ARCADE_TURNED };

// What a set needs beyond its image: its ARCADE_* controls, and the opcode bits its CPU swaps as it
// fetches them (OPCODE_SWAP_*)
struct ArcadeSetup {
	int controls;
	uint8_t opcodeSwap;
};

// A MAME VS. System, PlayChoice-10, NES cabinet or VT set as an NES 2.0 image (free() it), or NULL. name is the
// set's file name without its extension, if known; setChips gives another set's chips (a clone may
// keep only its own and need its parent's, a chip may be kept only in other sets), or NULL. setup gets
// what else the set needs.
uint8_t* arcadeBuild(const struct ArcadeChip* chips, int count, const char* name,
	const struct ArcadeChip* (*setChips)(const char* set, int* count), size_t* imageSize, struct ArcadeSetup* setup);
