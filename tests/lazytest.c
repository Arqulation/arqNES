/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// lazytest [rounds] [seed]: the APU's shortcuts against its plain cycles, on random register writes, reads
// and sample bytes. Two machines get the same: one runs the cycles between them with apuRun(), the other
// calls apuCycle() for each. Both must hold the same state and the same sound, and nothing the CPU could
// tell may change within the cycles apuQuietCycles() gave.

static uint64_t rng;

static uint32_t next(void) {
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return (uint32_t) (rng >> 16);
}

static bool wanted(const struct NES* nes) {
	return nes->apu.dmc.reading && !nes->apu.dmc.full;
}

static int failed(const char* what, int round, int op, int n) {
	printf("FAIL round %d, step %d, %d cycles: %s\n", round, op, n, what);
	return 1;
}

static void restart(struct NES* nes, int16_t* audio, enum Region region, bool hard) {
	nesReset(nes, hard);
	nesSetRegion(nes, region);
	nesApuSync(nes);
	nes->audioOut = audio;
	nes->audioCount = 0;
	nes->audioCapacity = 1 << 20;
}

int main(int argc, char** argv) {
	int const rounds = argc > 1 ? atoi(argv[1]) : 200;
	rng = argc > 2 ? strtoull(argv[2], NULL, 0) * 0x9E3779B97F4A7C15u + 1 : 0x2A03;
	static struct NES bulk, plain;
	static int16_t bulkAudio[1 << 20], plainAudio[1 << 20];
	// 16 KB of NROM: a JMP to itself
	static uint8_t rom[16 + 0x4000 + 0x2000] = { 'N', 'E', 'S', 0x1A, 1, 1, 0, 0, [16] = 0x4C, 0x00, 0xC0 };
	rom[16 + 0x3FFD] = 0xC0;
	nesInit(&bulk);
	nesInit(&plain);
	if (!nesLoad(&bulk, rom, sizeof(rom)) || !nesLoad(&plain, rom, sizeof(rom))) {
		return 2;
	}
	uint64_t cycles = 0, asked = 0, granted = 0;
	for (int round = 0; round < rounds; round++) {
		enum Region const region = round % 3 == 2 ? REGION_PAL : REGION_NTSC;
		bool const hard = next() & 1;
		restart(&bulk, bulkAudio, region, hard);
		restart(&plain, plainAudio, region, hard);
		// The two halves of a cycle's phase, and the frontend's mixer now and then
		bool const stereo = round % 5 == 4;
		for (int i = 0; i < 2; i++) {
			struct NES* nes = i ? &plain : &bulk;
			nes->apu.stereo = nes->mixer.custom = stereo;
			nes->apu.mixDirty = true;
			for (int c = 0; c < MIX_CHANNELS; c++) {
				nes->mixer.gain[c][0] = 0.25f * (float) (c + 1);
				nes->mixer.gain[c][1] = 1;
			}
		}
		for (int op = 0; op < 400; op++) {
			// A write, a read, or the byte a sample DMA brings
			uint32_t const what = next();
			for (int i = 0; i < 2; i++) {
				struct NES* nes = i ? &plain : &bulk;
				if (wanted(nes) && what & 3) {
					nes->apu.dmc.buffer = (uint8_t) (what >> 8);
					nes->apu.dmc.full = nes->apu.dmc.fetched = true;
				} else if ((what >> 2 & 7) == 0) {
					nes->cpu.addressBus = 0x4015;
					apuBusRead(nes, nes->cpu.openBus, 0x4015, false);
				} else {
					uint16_t address = 0x4000 + (what >> 8 & 0x1F) % 0x18;
					uint8_t value = (uint8_t) (what >> 16);
					if (address == 0x4014) {
						address = 0x4015;
						value |= 0x1F;
					} else if (address == 0x4013 && what >> 31) {
						value &= 3;
					} else if ((address & 0xFFF3) == 0x4003) {
						value &= what >> 30 & 1 ? 0xF8 : 0xFF;
					}
					apuWrite(nes, address, value);
				}
			}
			int const range = next() & 7;
			int n = 1 + (int) (next() % (range < 3 ? 6 : range < 6 ? 400 : range < 7 ? 8000 : 40000));
			for (int left = n; left > 0;) {
				// Quiet stretches, checked on the plain machine, end where the CPU would look
				int quiet = apuQuietCycles(&plain);
				uint8_t const line = plain.cpu.irqLine;
				bool const want = wanted(&plain);
				int part = quiet < 1 ? 1 : quiet < left ? quiet : left;
				asked++;
				granted += (uint64_t) part;
				for (int k = 0; k < part; k++) {
					apuCycle(&plain);
					if (quiet > 0 && (plain.cpu.irqLine != line || wanted(&plain) != want)) {
						printf("quiet %d, changed on cycle %d\n", quiet, k + 1);
						return failed("a change inside the quiet cycles", round, op, n);
					}
				}
				left -= part;
				bulk.apuPending += part;
				// In most waits a sample goes on playing: its byte comes within a few cycles
				if (want && op % 4 && next() & 1) {
					nesApuSync(&bulk);
					uint8_t const byte = (uint8_t) next();
					for (int i = 0; i < 2; i++) {
						struct NES* nes = i ? &plain : &bulk;
						if (wanted(nes)) {
							nes->apu.dmc.buffer = byte;
							nes->apu.dmc.full = nes->apu.dmc.fetched = true;
						}
					}
				}
			}
			nesApuSync(&bulk);
			cycles += (uint64_t) n;
			if (memcmp(&bulk.apu, &plain.apu, sizeof(bulk.apu))) {
				const uint8_t* a = (const uint8_t*) &bulk.apu;
				const uint8_t* b = (const uint8_t*) &plain.apu;
				for (size_t i = 0; i < sizeof(bulk.apu); i++) {
					if (a[i] != b[i]) {
						printf("byte %zu: %02x, plain %02x\n", i, a[i], b[i]);
					}
				}
				return failed("struct Apu", round, op, n);
			}
			if (bulk.apuPending || bulk.cpu.irqLine != plain.cpu.irqLine || apuQuietCycles(&bulk) != apuQuietCycles(&plain)) {
				return failed("IRQ line or pending cycles", round, op, n);
			}
			if (op % 16 == 0) {
				bulk.audioCount = plain.audioCount = 0;
			}
			apuFlushAudio(&bulk);
			apuFlushAudio(&plain);
			if (bulk.audioCount != plain.audioCount || memcmp(bulkAudio, plainAudio, bulk.audioCount * 2)) {
				return failed("sound", round, op, n);
			}
		}
	}
	printf("SAME: %d rounds, %llu cycles; quiet stretches of %llu on average\n", rounds, (unsigned long long) cycles,
		(unsigned long long) (granted / asked));
	nesFree(&bulk);
	nesFree(&plain);
	return 0;
}
