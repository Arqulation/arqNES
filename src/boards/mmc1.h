/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_NES_MMC1_H
#define ARQ_NES_MMC1_H

#include "board.h"

struct Mmc1 {
	uint8_t shift, count;
	uint8_t control, chr0, chr1, prg;
	uint64_t lastWrite;
};

// A write to $8000-$FFFF through the serial port: whether it changed the registers
bool mmc1Take(struct NES*, struct Mmc1*, uint16_t address, uint8_t value);

#endif
