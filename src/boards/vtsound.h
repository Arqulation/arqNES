/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_NES_VTSOUND_H
#define ARQ_NES_VTSOUND_H

#include "nes.h"

// A VT369's sound CPU (vtsound.c): its registers, timer, adder, ADPCM decoder and DACs. Its RAM is in
// the cartridge's work RAM.
struct VtSound {
	uint16_t pc;
	uint8_t a, x, y, s, p, bank;
	bool running, irq, jammed;
	// Its cycles run past the CPU's (in 1/65536ths), and its timer's cycles to the next tick
	int32_t ahead, timer;
	uint16_t period;
	uint8_t timerControl, adderAddress[2], adder[2], adpcmAddress[2], adpcm[2], dac[4];
	int16_t out[2];
	// A loop it's in that changes nothing until the timer ticks (turn cycles round), and how it was
	// found: its registers when it last jumped back, the cycles since, and whether it's written since
	bool idle, marked, wrote;
	uint8_t mark[7];
	int32_t since, turn;
};

// $4162: 0x0D lets it run from its reset vector, anything else holds it in reset
void vtSoundControl(struct VtSound*, struct NES*, uint8_t value);
// The CPU wrote what the sound CPU reads, so a loop it waits in may not be idle
void vtSoundWake(struct VtSound*);
// Where the sound CPU's data bank reads the flash: from start, within the window mask leaves, past high
struct VtFlash {
	uint32_t start, mask, high;
};

// The CPU's cycles passed, with its level over them for Board.audioSum
void vtSoundRun(struct VtSound*, struct NES*, int cycles, struct VtFlash window);

#endif
