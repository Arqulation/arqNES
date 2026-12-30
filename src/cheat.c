/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"
#include "genie.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

// Cheats: Game Genie codes, raw ones and Pro Action Replay ones. Codes at $8000 and up change what the CPU reads there (when
// the ROM holds the compare value, for codes that have one); codes below hold a RAM byte at a value,
// set again every frame. The codes that are on, the main console's alone; and for each address from
// $8000, its first code's number and from each code the next one's for the same address, in the order
// given (numbers from 1; 0 for none), so that a read looks only at its own.
static struct Cheat cheats[MAX_CHEATS];
static uint16_t firstAt[0x8000], nextAt[MAX_CHEATS];

static int genieDigit(char c) {
	static const char letters[] = "APZLGITYEOXUKSVN";
	const char* p = strchr(letters, toupper((unsigned char) c));
	return c && p ? (int) (p - letters) : -1;
}

static bool parseGenie(const char* code, size_t length, struct Cheat* cheat) {
	int n[8];
	if (length != 6 && length != 8) {
		return false;
	}
	for (size_t i = 0; i < length; i++) {
		if ((n[i] = genieDigit(code[i])) < 0) {
			return false;
		}
	}
	cheat->address = 0x8000 | ((n[3] & 7) << 12) | ((n[5] & 7) << 8) | ((n[4] & 8) << 8) | ((n[2] & 7) << 4) |
		((n[1] & 8) << 4) | (n[4] & 7) | (n[3] & 8);
	cheat->value = ((n[1] & 7) << 4) | ((n[0] & 8) << 4) | (n[0] & 7) | ((length == 6 ? n[5] : n[7]) & 8);
	cheat->compare = length == 8 ? ((n[7] & 7) << 4) | ((n[6] & 8) << 4) | (n[6] & 7) | (n[5] & 8) : -1;
	return true;
}

// AAAA:VV or AAAA?CC:VV, in hex
static bool parseRaw(const char* code, size_t length, struct Cheat* cheat) {
	char text[16];
	if (length >= sizeof(text)) {
		return false;
	}
	memcpy(text, code, length);
	text[length] = 0;
	unsigned address, value, compare;
	char tail;
	if (sscanf(text, "%4x?%2x:%2x%c", &address, &compare, &value, &tail) == 3) {
		cheat->compare = (int16_t) compare;
	} else if (sscanf(text, "%4x:%2x%c", &address, &value, &tail) == 2) {
		cheat->compare = -1;
	} else {
		return false;
	}
	cheat->address = address;
	cheat->value = value;
	return true;
}

// The Pro Action Replay's: 00AAAAVV in hex, a RAM address and its value. Lists often leave zeros off the front.
static bool parseActionReplay(const char* code, size_t length, struct Cheat* cheat) {
	if (length < 4 || length > 8) {
		return false;
	}
	uint32_t digits = 0;
	for (size_t i = 0; i < length; i++) {
		int const c = toupper((unsigned char) code[i]);
		if (!isxdigit(c)) {
			return false;
		}
		digits = digits << 4 | (uint32_t) (c <= '9' ? c - '0' : c - 'A' + 10);
	}
	if (digits >> 8 >= 0x8000) {
		return false;
	}
	cheat->address = (uint16_t) (digits >> 8);
	cheat->value = (uint8_t) digits;
	cheat->compare = -1;
	return true;
}

bool nesCheatParse(const char* code, size_t length, struct Cheat* cheat) {
	return parseGenie(code, length, cheat) || parseRaw(code, length, cheat) || parseActionReplay(code, length, cheat);
}

void nesCheatClear(struct NES* nes) {
	nes->cheatCount = 0;
	nes->cheatPages = 0;
	memset(firstAt, 0, sizeof(firstAt));
	// A Game Genie's codes stay
	genieCheatPages(nes);
}

// One or more codes, joined by '+', spaces or commas; false if any can't be read or there's no more room
// (cheatCount is MAX_CHEATS then)
bool nesCheatAdd(struct NES* nes, const char* codes) {
	bool ok = true;
	while (*codes) {
		size_t length = strcspn(codes, "+ ,;\t\r\n");
		struct Cheat cheat;
		if (length) {
			if (nesCheatParse(codes, length, &cheat) && nes->cheatCount < MAX_CHEATS) {
				cheats[nes->cheatCount++] = cheat;
				if (cheat.address >= 0x8000) {
					nes->cheatPages |= 1 << (cheat.address >> 12);
					uint16_t* at = &firstAt[cheat.address & 0x7FFF];
					while (*at) {
						at = &nextAt[*at - 1];
					}
					*at = (uint16_t) nes->cheatCount;
					nextAt[nes->cheatCount - 1] = 0;
				}
			} else {
				ok = false;
			}
		}
		codes += length;
		codes += *codes != 0;
	}
	return ok;
}

uint8_t nesCheatRead(const struct NES* nes, uint16_t address, uint8_t value) {
	(void) nes;
	for (int i = address >= 0x8000 ? firstAt[address & 0x7FFF] : 0; i; i = nextAt[i - 1]) {
		const struct Cheat* c = &cheats[i - 1];
		if (c->compare < 0 || c->compare == value) {
			return c->value;
		}
	}
	return value;
}

void nesCheatFrame(struct NES* nes) {
	for (int i = 0; i < nes->cheatCount; i++) {
		const struct Cheat* c = &cheats[i];
		if (c->address < 0x2000) {
			*nesRam(nes, c->address) = c->value;
		} else if (c->address < 0x8000 && c->address >= 0x4020) {
			uint8_t* page = nes->prgPages[c->address >> 12];
			if (page && nes->prgWritable[c->address >> 12]) {
				page[c->address & 0xFFF] = c->value;
			}
		}
	}
}
