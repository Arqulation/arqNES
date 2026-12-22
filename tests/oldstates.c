/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// oldstates <rom> <state> [rounds] [seed]: a state that arqNES 1.0 to 1.8 saved for this ROM (coretest's
// CORETEST_KEEP writes one with an old core) loads in every PPU mode, and what it makes saves and loads as
// it is; then the same state cut short and with bytes changed, which must be refused or do no harm (build
// with -fsanitize=address,undefined to see).

enum { HEADER = 16, OLD_NES = 141520, FRAMES = 4 };

static uint64_t rng = 0x2A03;
static int failures;

static uint32_t next(void) {
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return (uint32_t) (rng >> 16);
}

static uint8_t* readFile(const char* path, size_t* size) {
	FILE* f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "can't read %s\n", path);
		exit(2);
	}
	fseek(f, 0, SEEK_END);
	*size = (size_t) ftell(f);
	rewind(f);
	uint8_t* data = malloc(*size);
	*size = fread(data, 1, *size, f);
	fclose(f);
	return data;
}

// Loads one as the core does: 0 if it isn't an old state, 1 if the checks refuse it, 2 if it's taken
static int load(struct NES* nes, const uint8_t* data, size_t size) {
	// A copy of its exact size, so that a read past it shows
	uint8_t* const copy = malloc(size ? size : 1);
	memcpy(copy, data, size);
	uint8_t* const upgraded = nesStateUpgrade(nes, copy, &size);
	int const result = !upgraded ? 0 : nesLoadState(nes, upgraded, size) ? 2 : 1;
	free(upgraded);
	free(copy);
	return result;
}

// Runs a few frames, and between them checks that the machine's own state takes it back where it was
static void run(struct NES* nes, struct NES* other, int round) {
	size_t const size = nesStateSize(nes);
	uint8_t* const first = malloc(size);
	uint8_t* const second = malloc(size);
	for (int frame = 0; frame < FRAMES; frame++) {
		nesSaveState(nes, first, size);
		if (!nesLoadState(other, first, size)) {
			printf("FAIL round %d: its own state refused\n", round);
			failures++;
			break;
		}
		nesSaveState(other, second, size);
		if (memcmp(first, second, size)) {
			printf("FAIL round %d: its own state saved again differs\n", round);
			failures++;
			break;
		}
		nesRunFrame(nes);
	}
	free(first);
	free(second);
}

int main(int argc, char** argv) {
	if (argc < 3) {
		fprintf(stderr, "usage: oldstates <rom> <state> [rounds] [seed]\n");
		return 2;
	}
	size_t romSize, size;
	uint8_t* const rom = readFile(argv[1], &romSize);
	uint8_t* const state = readFile(argv[2], &size);
	int const rounds = argc > 3 ? atoi(argv[3]) : 300;
	rng = argc > 4 ? strtoull(argv[4], NULL, 0) * 0x9E3779B97F4A7C15u + 1 : rng;
	static struct NES nes, other;
	static int16_t audio[8192];
	static const char* const names[3] = { "Fast", "Balanced", "Exact" };
	uint8_t* const bad = malloc(size);
	for (int ppu = 0; ppu < 3; ppu++) {
		struct NES* const both[2] = { &nes, &other };
		for (int i = 0; i < 2; i++) {
			nesInit(both[i]);
			both[i]->audioOut = audio;
			both[i]->audioCapacity = 8192;
			both[i]->dotPpu = ppu == 1;
			both[i]->exactPpu = ppu == 2;
			if (!nesLoad(both[i], rom, romSize)) {
				printf("UNSUPPORTED\n");
				return 3;
			}
		}
		int const whole = load(&nes, state, size);
		if (whole != 2) {
			printf("FAIL %s: %s\n", names[ppu], whole ? "refused" : "not a version 1 state of this ROM");
			return 1;
		}
		run(&nes, &other, -1);
		int counts[3] = { 0, 0, 0 };
		for (int round = 0; round < rounds; round++) {
			memcpy(bad, state, size);
			size_t cut = size;
			switch (round % 4) {
			case 0:
				cut = next() % size;
				break;
			case 1:
				// The CPU, the PPU and the APU, a few bytes or nearly all
				for (uint32_t n = 0, rare = 1 + next() % 200; n < 3144; n++) {
					if ((n < 40 || n >= 2960) && next() % rare == 0) {
						bad[HEADER + n] = (uint8_t) next();
					}
				}
				// Cycle counts that fit the rest pass its checks more often
				memcpy(bad + HEADER + 8, state + HEADER + 8, 8);
				memcpy(bad + HEADER + 3120, state + HEADER + 3120, 8);
				break;
			case 2:
				for (uint32_t n = 1 + next() % 40; n; n--) {
					bad[HEADER + next() % OLD_NES] = (uint8_t) next();
				}
				break;
			case 3:
				// Anywhere, the header, the page tags and the memories too
				for (uint32_t n = 1 + next() % 8; n; n--) {
					bad[next() % 4 ? HEADER + OLD_NES + next() % (size - HEADER - OLD_NES) : next() % size] = (uint8_t) next();
				}
				break;
			}
			int const result = load(&nes, bad, cut);
			counts[result]++;
			if (result == 2) {
				run(&nes, &other, round);
			}
		}
		printf("%s: loads; damaged ones: %d run, %d refused, %d not taken for old states\n", names[ppu], counts[2], counts[1], counts[0]);
		nesFree(&nes);
		nesFree(&other);
	}
	free(bad);
	free(state);
	free(rom);
	printf(failures ? "%d FAILED\n" : "PASS\n", failures);
	return failures != 0;
}
