/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef KEYPAGES_H
#define KEYPAGES_H

// The on-screen keyboard's pages (Arqulators' osk.h) for each keyboard and mahjong panel a game can have
#include "osk.h"

enum KeyPages { KEYPAGES_NONE, KEYPAGES_FAMICOM, KEYPAGES_SUBOR, KEYPAGES_YUXING, KEYPAGES_MAHJONG };

// A key's target: OSK_PC for a libretro key code, as the core reads the keyboards and panels, or controller 1's
// buttons (NES.pads' bits), which the panels' Select and Start are
enum { KEY_PAD = 1 };

// Gives the on-screen keyboard a machine's pages, or none
void keyPagesUse(enum KeyPages);

#endif
