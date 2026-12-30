/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "keypages.h"

#define COUNT(a) (sizeof(a) / sizeof(*(a)))
#define K(label, row, x, width, key) { label, row, x, width, OSK_PC, RETROK_##key }

// The Famicom's keyboard as its keys are (NESdev Wiki, "Family BASIC Keyboard"), with what Shift makes them, which
// isn't as on a PC's. YEN is its yen sign's.
static const struct OskKey famicomKeys[] = {
	K("F1", 0, 0, 2, F1), K("F2", 0, 2, 2, F2), K("F3", 0, 4, 2, F3), K("F4", 0, 6, 2, F4), K("F5", 0, 8, 2, F5),
	K("F6", 0, 10, 2, F6), K("F7", 0, 12, 2, F7), K("F8", 0, 14, 2, F8), K("HOME", 0, 16, 4, HOME),
	K("INS", 0, 20, 3, INSERT), K("DEL", 0, 23, 3, BACKSPACE),
	K("1\n!", 1, 0, 2, 1), K("2\n\"", 1, 2, 2, 2), K("3\n#", 1, 4, 2, 3), K("4\n$", 1, 6, 2, 4),
	K("5\n%", 1, 8, 2, 5), K("6\n&", 1, 10, 2, 6), K("7\n'", 1, 12, 2, 7), K("8\n(", 1, 14, 2, 8),
	K("9\n)", 1, 16, 2, 9), K("0", 1, 18, 2, 0), K("-\n=", 1, 20, 2, MINUS), K("\3", 1, 22, 2, EQUALS),
	K("YEN", 1, 24, 2, BACKSLASH), K("STOP", 1, 26, 4, END),
	K("ESC", 2, 0, 3, ESCAPE), K("Q", 2, 3, 2, q), K("W", 2, 5, 2, w), K("E", 2, 7, 2, e), K("R", 2, 9, 2, r),
	K("T", 2, 11, 2, t), K("Y", 2, 13, 2, y), K("U", 2, 15, 2, u), K("I", 2, 17, 2, i), K("O", 2, 19, 2, o),
	K("P", 2, 21, 2, p), K("@", 2, 23, 2, BACKQUOTE), K("[", 2, 25, 2, LEFTBRACKET), K("RETURN", 2, 27, 5, RETURN),
	K("CTR", 3, 0, 4, LCTRL), K("A", 3, 4, 2, a), K("S", 3, 6, 2, s), K("D", 3, 8, 2, d), K("F", 3, 10, 2, f),
	K("G", 3, 12, 2, g), K("H", 3, 14, 2, h), K("J", 3, 16, 2, j), K("K", 3, 18, 2, k), K("L", 3, 20, 2, l),
	K(";\n+", 3, 22, 2, SEMICOLON), K(":\n*", 3, 24, 2, QUOTE), K("]", 3, 26, 2, RIGHTBRACKET),
	K("KANA", 3, 28, 4, RALT),
	K("SHIFT\n\1", 4, 0, 5, LSHIFT), K("Z", 4, 5, 2, z), K("X", 4, 7, 2, x), K("C", 4, 9, 2, c),
	K("V", 4, 11, 2, v), K("B", 4, 13, 2, b), K("N", 4, 15, 2, n), K("M", 4, 17, 2, m), K(",\n<", 4, 19, 2, COMMA),
	K(".\n>", 4, 21, 2, PERIOD), K("/\n?", 4, 23, 2, SLASH), K("_", 4, 25, 2, RCTRL),
	K("SHIFT\n\1", 4, 27, 5, RSHIFT),
	K("GRPH", 5, 0, 4, LALT), K("SPACE", 5, 4, 20, SPACE), K("{", 5, 24, 2, LEFT), K("~", 5, 26, 2, DOWN),
	K("^", 5, 28, 2, UP), K("}", 5, 30, 2, RIGHT),
};
static const struct OskPage famicomPage = { "FAMILY BASIC KEYBOARD", famicomKeys, COUNT(famicomKeys), "DEL", "RETURN" };

// The mahjong panels: the tiles in the hand, left to right, and the calls. Their Select and Start are read as
// controller 1's.
static const struct OskKey mahjongKeys[] = {
	K("A", 0, 0, 4, a), K("B", 0, 4, 4, b), K("C", 0, 8, 4, c), K("D", 0, 12, 4, d), K("E", 0, 16, 4, e), K("F", 0, 20, 4, f), K("G", 0, 24, 4, g),
	K("H", 0, 28, 4, h), K("I", 0, 32, 4, i), K("J", 0, 36, 4, j), K("K", 0, 40, 4, k), K("L", 0, 44, 4, l), K("M", 0, 48, 4, m), K("N", 0, 52, 4, n),
	{ "SEL", 1, 0, 8, KEY_PAD, 0x04 }, { "START", 1, 8, 8, KEY_PAD, 0x08 }, K("KAN", 1, 16, 8, LCTRL),
	K("PON", 1, 24, 8, LALT), K("CHI", 1, 32, 8, SPACE), K("REACH", 1, 40, 8, LSHIFT), K("RON", 1, 48, 8, z),
};
static const struct OskPage mahjongPage = { "MAHJONG PANEL", mahjongKeys, COUNT(mahjongKeys), NULL, "START" };
#undef K

// The other two are laid out as a PC's, without a few of its keys (ending in 0)
static const uint16_t suborLacks[] = { RETROK_RSHIFT, RETROK_LALT, RETROK_KP_EQUALS, RETROK_PRINT, RETROK_SCROLLOCK,
	RETROK_PAUSE, RETROK_MENU, RETROK_LSUPER, RETROK_RALT, RETROK_KP_ENTER, 0 };
static const uint16_t yuxingLacks[] = { RETROK_RSHIFT, RETROK_KP_EQUALS, RETROK_PRINT, RETROK_RALT, 0 };

static struct OskKey someKeys[2][OSK_KEYS_MOST];
static struct OskPage somePages[2];

static void pageWithout(unsigned at, const struct OskPage* from, const uint16_t* lacks) {
	unsigned count = 0;
	for (unsigned i = 0; i < from->count && count < OSK_KEYS_MOST; i++) {
		const uint16_t* l = lacks;
		while (*l && *l != from->keys[i].code) {
			l++;
		}
		if (!*l) {
			someKeys[at][count++] = from->keys[i];
		}
	}
	somePages[at] = *from;
	somePages[at].keys = someKeys[at];
	somePages[at].count = count;
}

void keyPagesUse(enum KeyPages which) {
	static enum KeyPages made;
	const struct OskPage* pages[2] = { &somePages[0], &somePages[1] };
	unsigned count = 2;
	switch (which) {
	case KEYPAGES_NONE:
		count = 0;
		break;
	case KEYPAGES_FAMICOM:
		pages[0] = &famicomPage;
		count = 1;
		break;
	case KEYPAGES_MAHJONG:
		pages[0] = &mahjongPage;
		count = 1;
		break;
	case KEYPAGES_SUBOR:
	case KEYPAGES_YUXING:
		if (made != which) {
			made = which;
			oskUse(NULL, 0); // the pages are at the same place for both
			const uint16_t* const lacks = which == KEYPAGES_SUBOR ? suborLacks : yuxingLacks;
			pageWithout(0, &oskPcKeyboard, lacks);
			pageWithout(1, &oskPcNumbers, lacks);
		}
		break;
	}
	oskUse(pages, count);
}
