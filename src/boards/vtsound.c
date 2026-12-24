/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "vtsound.h"

#include <string.h>

// A VT369's sound CPU as MAME 0.289 has it (nes_vt369_vtunknown_soc.cpp, vt3xx_spu, vt369_adpcm): a
// 6502, decimal mode and the undocumented opcodes included, on the 21.48 MHz crystal, with PHX, PHY,
// PLX, PLY, an add to X, and loads from the flash through a data bank. $0000-$17FF is its own RAM,
// $1800-$1FFF the sound RAM the CPU sees at $4800, $4000-$4FFF the internal ROM, and its vectors come
// from the sound RAM's top. A timer interrupts it; an adder sums four words, an ADPCM decoder steps a
// six-byte voice in the sound RAM, and two DACs play what it computes.

// Where it lives in work RAM: the sound RAM, the internal ROM, its own RAM
enum { SOUND_RAM = 0x2800, INTERNAL_ROM = 0x3000, CPU_RAM = 0x5000 };
enum { CRYSTAL = 21477272 };
enum { C = 1, Z = 2, I = 4, D = 8, B = 0x10, U = 0x20, V = 0x40, N = 0x80 };
enum { IMP, IMM, ZP, ZPX, ZPY, ABS, ABX, ABY, IND, IDX, IDY };

static const uint8_t modes[256] = {
	IMP, IDX, IMP, IDX, ZP, ZP, ZP, ZP, IMP, IMM, IMP, IMM, ABS, ABS, ABS, ABS,
	IMM, IDY, IMP, IDY, ZPX, ZPX, ZPX, ZPX, IMP, ABY, IMP, ABY, ABX, ABX, ABX, ABX,
	ABS, IDX, IMP, IDX, ZP, ZP, ZP, ZP, IMP, IMM, IMP, IMM, ABS, ABS, ABS, ABS,
	IMM, IDY, IMP, IDY, IMP, ZPX, ZPX, ZPX, IMP, ABY, IMP, ABY, IMP, ABX, ABX, ABX,
	IMP, IDX, IMP, IDX, ZP, ZP, ZP, ZP, IMP, IMM, IMP, IMM, ABS, ABS, ABS, ABS,
	IMM, IDY, IMP, IDY, ZPX, ZPX, ZPX, ZPX, IMP, ABY, IMP, ABY, ABX, ABX, ABX, ABX,
	IMP, IDX, ABS, IDX, ZP, ZP, ZP, ZP, IMP, IMM, IMP, IMM, IND, ABS, ABS, ABS,
	IMM, IDY, IMP, IDY, ZPX, ZPX, ZPX, ZPX, IMP, ABY, IMP, ABY, ABX, ABX, ABX, ABX,
	IMM, IDX, IMM, IDX, ZP, ZP, ZP, ZP, IMP, IMM, IMP, IMM, ABS, ABS, ABS, ABS,
	IMM, IDY, IMP, IDY, ZPX, ZPX, ZPY, ZPY, IMP, ABY, IMP, ABY, ABX, ABX, ABY, ABY,
	IMM, IDX, IMM, IDX, ZP, ZP, ZP, IMP, IMP, IMM, IMP, IMM, ABS, ABS, ABS, ABS,
	IMM, IDY, IMP, IDY, ZPX, ZPX, ZPY, IMP, IMP, ABY, IMP, ABY, ABX, ABX, ABY, IMP,
	IMM, IDX, IMP, IDX, ZP, ZP, ZP, ZP, IMP, IMM, IMP, IMM, ABS, ABS, ABS, ABS,
	IMM, IDY, IMP, IDY, ZPX, ZPX, ZPX, ZPX, IMP, ABY, IMP, ABY, ABX, ABX, ABX, ABX,
	IMM, IDX, IMM, IDX, ZP, ZP, ZP, ZP, IMP, IMM, IMP, IMM, ABS, ABS, ABS, ABS,
	IMM, IDY, IMP, IDY, ZPX, ZPX, ZPX, ZPX, IMP, ABY, IMP, ABY, ABX, ABX, ABX, ABX,
};

static const uint8_t cycles[256] = {
	7, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 4, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
	6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 4, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
	6, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 3, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
	6, 6, 4, 8, 3, 3, 5, 5, 4, 2, 2, 2, 5, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
	2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, 2, 6, 2, 6, 4, 4, 4, 4, 2, 5, 2, 5, 5, 5, 5, 5,
	2, 6, 2, 6, 3, 3, 3, 5, 2, 2, 2, 2, 4, 4, 4, 4, 2, 5, 2, 5, 4, 4, 4, 4, 2, 4, 2, 4, 4, 4, 4, 4,
	2, 6, 3, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, 2, 5, 3, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
	2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, 2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7,
};

// The ADPCM decoder's step for each index and nibble 0-8 (NewRisingSun's measurements, as MAME has
// them); nibbles 9-15 are 16 - nibble's step negated
static const int8_t steps[16][9] = {
	{ 0, 14, 28, 42, 56, 70, 84, 97, -111 }, { 0, 13, 26, 39, 52, 65, 78, 91, -104 },
	{ 0, 11, 21, 32, 43, 54, 64, 75, -86 }, { 0, 9, 18, 27, 35, 44, 53, 62, -71 },
	{ 0, 7, 13, 20, 27, 34, 40, 47, -54 }, { 0, 6, 11, 17, 22, 28, 33, 39, -44 },
	{ 0, 5, 9, 14, 18, 23, 27, 32, -36 }, { 0, 4, 8, 11, 15, 19, 23, 26, -30 },
	{ 0, 3, 6, 9, 12, 15, 17, 20, -23 }, { 0, 2, 5, 7, 10, 12, 14, 17, -19 },
	{ 0, 2, 4, 6, 8, 10, 12, 14, -16 }, { 0, 2, 3, 5, 6, 8, 10, 11, -13 },
	{ 0, 1, 2, 4, 5, 6, 7, 9, -10 }, { 0, 1, 2, 3, 4, 5, 6, 7, -8 },
	{ 0, 1, 2, 3, 3, 4, 5, 6, -7 }, { 0, 1, 1, 2, 3, 4, 4, 5, -6 },
};

static uint8_t* soundRam(struct NES* nes, uint16_t a) {
	return &nes->cart.wram[SOUND_RAM | (a & 0x7FF)];
}

static uint8_t rd(struct VtSound* c, struct NES* nes, uint16_t a) {
	if (a < 0x1800) {
		return nes->cart.wram[CPU_RAM + a];
	}
	if (a < 0x2000) {
		return *soundRam(nes, a);
	}
	if (a >= 0x4000 && a < 0x5000) {
		return nes->cart.wram[INTERNAL_ROM | (a & 0xFFF)];
	}
	// The interrupt vector from $7F8, the others from $7FA up
	if (a >= 0xFFFA) {
		return *soundRam(nes, a >= 0xFFFE ? 0x7F8 + (a & 1) : 0x7FA + (a - 0xFFFA));
	}
	switch (a) {
	case 0x2210: case 0x2211:
		return c->adder[a & 1];
	case 0x2402: case 0x2403:
		return c->adpcm[a & 1];
	}
	return 0;
}

// The voice at address: its lead byte, the packed nibbles, volume, the last two outputs and its position
// (0-47); the next output, times the volume
static int32_t adpcmStep(struct NES* nes, uint16_t address) {
	uint8_t p[6];
	for (int i = 0; i < 6; i++) {
		p[i] = *soundRam(nes, (uint16_t) (address + i));
	}
	p[5] %= 48;
	int nibble = p[1] >> (p[5] & 1 ? 4 : 0) & 15;
	bool late = p[5] >= 24;
	int index = (p[0] - (late && (p[0] & 0x40) ? 1 : 0) + (late && (p[0] & 0x80) ? 2 : 0)) & 15;
	int step = nibble <= 8 ? steps[index][nibble] : -steps[index][16 - nibble];
	int8_t last = (int8_t) p[3], out = (int8_t) p[4];
	switch (p[0] >> 4 & 3) {
	case 0:
		out = (int8_t) step;
		break;
	case 1:
		out = (int8_t) (step + out);
		break;
	case 2:
		out = (int8_t) (step + out * 2 - last);
		break;
	case 3:
		out = (int8_t) (step + out - (last >> 1));
		break;
	}
	p[3] = p[4];
	p[4] = (uint8_t) out;
	p[5]++;
	for (int i = 0; i < 6; i++) {
		*soundRam(nes, (uint16_t) (address + i)) = p[i];
	}
	return out * (p[2] & 0x7F);
}

// Its timer ticks at the period / 8 Hz
static int32_t timerCycles(const struct VtSound* c) {
	return c->period >> 3 ? CRYSTAL / (c->period >> 3) : 0;
}

static void wr(struct VtSound* c, struct NES* nes, uint16_t a, uint8_t v) {
	c->wrote = true;
	if (a < 0x1800) {
		nes->cart.wram[CPU_RAM + a] = v;
		return;
	}
	if (a < 0x2000) {
		*soundRam(nes, a) = v;
		return;
	}
	switch (a) {
	case 0x2100:
		c->period = (uint16_t) ((c->period & 0xFF00) | v);
		break;
	case 0x2101:
		c->period = (uint16_t) ((c->period & 0x00FF) | v << 8);
		break;
	case 0x2102:
		// Bit 0 runs the timer, bit 1 lets it interrupt
		c->timerControl = v;
		c->timer = timerCycles(c);
		break;
	case 0x2205: case 0x2206: {
		c->adderAddress[a - 0x2205] = v;
		if (a == 0x2206) {
			uint16_t at = (uint16_t) (c->adderAddress[0] << 8 | c->adderAddress[1]);
			int32_t sum = 0;
			for (int i = 0; i < 4; i++) {
				uint16_t w = (uint16_t) (at + i * 2);
				sum += (int16_t) (rd(c, nes, w & 0x1FFF) | rd(c, nes, (w + 1) & 0x1FFF) << 8);
			}
			c->adder[0] = (uint8_t) (sum >> 8);
			c->adder[1] = (uint8_t) sum;
		}
		break;
	}
	case 0x2210: case 0x2211:
		c->adder[a & 1] = v;
		break;
	case 0x2400: case 0x2401:
		c->adpcmAddress[a & 1] = v;
		if (a == 0x2401) {
			int32_t out = adpcmStep(nes, (uint16_t) (c->adpcmAddress[0] << 8 | c->adpcmAddress[1]));
			c->adpcm[0] = (uint8_t) (out >> 8);
			c->adpcm[1] = (uint8_t) out;
		}
		break;
	case 0x2800: case 0x2801: case 0x2802: case 0x2803:
		// Two 16-bit DACs, high byte first; the low byte plays it
		c->dac[a & 3] = v;
		if (a & 1) {
			c->out[a >> 1 & 1] = (int16_t) (c->dac[a & 3] | c->dac[(a & 3) - 1] << 8);
		}
		break;
	}
}

static void setNZ(struct VtSound* c, uint8_t v) {
	c->p = (uint8_t) ((c->p & ~(N | Z)) | (v & N) | (v ? 0 : Z));
}

static void push(struct VtSound* c, struct NES* nes, uint8_t v) {
	c->wrote = true;
	nes->cart.wram[CPU_RAM + (0x100 | c->s--)] = v;
}

static uint8_t pull(struct VtSound* c, struct NES* nes) {
	return nes->cart.wram[CPU_RAM + (0x100 | ++c->s)];
}

static void adc(struct VtSound* c, uint8_t m) {
	unsigned carry = c->p & C, a = c->a;
	c->p &= (uint8_t) ~(N | V | Z | C);
	if (c->p & D) {
		// Decimal: Z from the binary sum, N and V from the high digit before it's adjusted
		unsigned lo = (a & 15) + (m & 15) + carry;
		if (lo > 9) {
			lo += 6;
		}
		unsigned hi = (a >> 4) + (m >> 4) + (lo > 15);
		if (!(uint8_t) (a + m + carry)) {
			c->p |= Z;
		} else if (hi & 8) {
			c->p |= N;
		}
		if (~(a ^ m) & (a ^ hi << 4) & 0x80) {
			c->p |= V;
		}
		if (hi > 9) {
			hi += 6;
		}
		if (hi > 15) {
			c->p |= C;
		}
		c->a = (uint8_t) (hi << 4 | (lo & 15));
		return;
	}
	unsigned sum = a + m + carry;
	if (~(a ^ m) & (a ^ sum) & 0x80) {
		c->p |= V;
	}
	if (sum > 0xFF) {
		c->p |= C;
	}
	c->a = (uint8_t) sum;
	setNZ(c, c->a);
}

static void sbc(struct VtSound* c, uint8_t m) {
	unsigned borrow = !(c->p & C), a = c->a;
	unsigned diff = a - m - borrow;
	c->p &= (uint8_t) ~(N | V | Z | C);
	if ((a ^ m) & (a ^ diff) & 0x80) {
		c->p |= V;
	}
	if (diff < 0x100) {
		c->p |= C;
	}
	setNZ(c, (uint8_t) diff);
	if (c->p & D) {
		// Decimal: the flags as in binary, the digits adjusted
		unsigned lo = (a & 15) - (m & 15) - borrow, hi = (a >> 4) - (m >> 4);
		if (lo & 0x10) {
			lo -= 6;
			hi--;
		}
		if (hi & 0x10) {
			hi -= 6;
		}
		c->a = (uint8_t) (hi << 4 | (lo & 15));
		return;
	}
	c->a = (uint8_t) diff;
}

static void compare(struct VtSound* c, uint8_t r, uint8_t m) {
	c->p = (uint8_t) ((c->p & ~C) | (r >= m ? C : 0));
	setNZ(c, (uint8_t) (r - m));
}

static uint8_t asl(struct VtSound* c, uint8_t v) {
	c->p = (uint8_t) ((c->p & ~C) | v >> 7);
	v = (uint8_t) (v << 1);
	setNZ(c, v);
	return v;
}

static uint8_t lsr(struct VtSound* c, uint8_t v) {
	c->p = (uint8_t) ((c->p & ~C) | (v & 1));
	v >>= 1;
	setNZ(c, v);
	return v;
}

static uint8_t rol(struct VtSound* c, uint8_t v) {
	uint8_t r = (uint8_t) (v << 1 | (c->p & C));
	c->p = (uint8_t) ((c->p & ~C) | v >> 7);
	setNZ(c, r);
	return r;
}

static uint8_t ror(struct VtSound* c, uint8_t v) {
	uint8_t r = (uint8_t) (v >> 1 | (c->p & C) << 7);
	c->p = (uint8_t) ((c->p & ~C) | (v & 1));
	setNZ(c, r);
	return r;
}

// A byte of the flash through the data bank
static uint8_t flash(struct NES* nes, const struct VtFlash* f, uint32_t address) {
	return nes->cart.prg[(((f->start + address) & f->mask) | f->high) % nes->cart.prgSize];
}

static uint16_t fetch16(struct VtSound* c, struct NES* nes) {
	uint8_t lo = rd(c, nes, c->pc++);
	return (uint16_t) (lo | rd(c, nes, c->pc++) << 8);
}

// One instruction, or the timer's interrupt; its cycles
static int step(struct VtSound* c, struct NES* nes, const struct VtFlash* f) {
	if (c->irq && !(c->p & I)) {
		c->irq = false;
		push(c, nes, (uint8_t) (c->pc >> 8));
		push(c, nes, (uint8_t) c->pc);
		push(c, nes, (uint8_t) ((c->p & ~B) | U));
		c->p |= I;
		c->pc = (uint16_t) (rd(c, nes, 0xFFFE) | rd(c, nes, 0xFFFF) << 8);
		return 7;
	}
	uint8_t op = rd(c, nes, c->pc++);
	int n = cycles[op];
	uint16_t ea = 0;
	switch (modes[op]) {
	case IMM:
		ea = c->pc++;
		break;
	case ZP:
		ea = rd(c, nes, c->pc++);
		break;
	case ZPX:
		ea = (uint8_t) (rd(c, nes, c->pc++) + c->x);
		break;
	case ZPY:
		ea = (uint8_t) (rd(c, nes, c->pc++) + c->y);
		break;
	case ABS: case IND:
		ea = fetch16(c, nes);
		break;
	case ABX:
		ea = (uint16_t) (fetch16(c, nes) + c->x);
		break;
	case ABY:
		ea = (uint16_t) (fetch16(c, nes) + c->y);
		break;
	case IDX: {
		uint8_t z = (uint8_t) (rd(c, nes, c->pc++) + c->x);
		ea = (uint16_t) (rd(c, nes, z) | rd(c, nes, (uint8_t) (z + 1)) << 8);
		break;
	}
	case IDY: {
		uint8_t z = rd(c, nes, c->pc++);
		ea = (uint16_t) ((rd(c, nes, z) | rd(c, nes, (uint8_t) (z + 1)) << 8) + c->y);
		break;
	}
	}
	uint8_t m, h = (uint8_t) ((ea >> 8) + 1);
	switch (op) {
	// Loads, stores and transfers
	case 0xA1: case 0xA5: case 0xA9: case 0xAD: case 0xB1: case 0xB5: case 0xB9: case 0xBD:
		setNZ(c, c->a = rd(c, nes, ea));
		break;
	case 0xA2: case 0xA6: case 0xAE: case 0xB6: case 0xBE:
		setNZ(c, c->x = rd(c, nes, ea));
		break;
	case 0xA0: case 0xA4: case 0xAC: case 0xB4: case 0xBC:
		setNZ(c, c->y = rd(c, nes, ea));
		break;
	case 0xA3: case 0xAF: case 0xB3:
		setNZ(c, c->a = c->x = rd(c, nes, ea));
		break;
	case 0x81: case 0x85: case 0x8D: case 0x91: case 0x95: case 0x99: case 0x9D:
		wr(c, nes, ea, c->a);
		break;
	case 0x86: case 0x8E: case 0x96:
		wr(c, nes, ea, c->x);
		break;
	case 0x84: case 0x8C: case 0x94:
		wr(c, nes, ea, c->y);
		break;
	case 0x83: case 0x87: case 0x8F: case 0x97:
		wr(c, nes, ea, c->a & c->x);
		break;
	case 0x93: case 0x9F:
		wr(c, nes, ea, c->a & c->x & h);
		break;
	case 0x9B:
		c->s = c->a & c->x;
		wr(c, nes, ea, c->s & h);
		break;
	case 0x9C:
		wr(c, nes, ea, c->y & h);
		break;
	case 0x9E:
		wr(c, nes, ea, c->x & h);
		break;
	case 0xBB:
		setNZ(c, c->a = c->x = c->s = rd(c, nes, ea) & c->s);
		break;
	case 0xAA:
		setNZ(c, c->x = c->a);
		break;
	case 0xA8:
		setNZ(c, c->y = c->a);
		break;
	case 0x8A:
		setNZ(c, c->a = c->x);
		break;
	case 0x98:
		setNZ(c, c->a = c->y);
		break;
	case 0xBA:
		setNZ(c, c->x = c->s);
		break;
	case 0x9A:
		c->s = c->x;
		break;
	// Arithmetic and logic
	case 0x01: case 0x05: case 0x09: case 0x0D: case 0x11: case 0x15: case 0x19: case 0x1D:
		setNZ(c, c->a |= rd(c, nes, ea));
		break;
	case 0x21: case 0x25: case 0x29: case 0x2D: case 0x31: case 0x35: case 0x39: case 0x3D:
		setNZ(c, c->a &= rd(c, nes, ea));
		break;
	case 0x41: case 0x45: case 0x49: case 0x4D: case 0x51: case 0x55: case 0x59: case 0x5D:
		setNZ(c, c->a ^= rd(c, nes, ea));
		break;
	case 0x61: case 0x65: case 0x69: case 0x6D: case 0x71: case 0x75: case 0x79: case 0x7D:
		adc(c, rd(c, nes, ea));
		break;
	case 0xE1: case 0xE5: case 0xE9: case 0xEB: case 0xED: case 0xF1: case 0xF5: case 0xF9: case 0xFD:
		sbc(c, rd(c, nes, ea));
		break;
	case 0xC1: case 0xC5: case 0xC9: case 0xCD: case 0xD1: case 0xD5: case 0xD9: case 0xDD:
		compare(c, c->a, rd(c, nes, ea));
		break;
	case 0xE0: case 0xE4: case 0xEC:
		compare(c, c->x, rd(c, nes, ea));
		break;
	case 0xC0: case 0xC4: case 0xCC:
		compare(c, c->y, rd(c, nes, ea));
		break;
	case 0x24: case 0x2C:
		m = rd(c, nes, ea);
		c->p = (uint8_t) ((c->p & ~(N | V | Z)) | (m & (N | V)) | (c->a & m ? 0 : Z));
		break;
	case 0x0B: case 0x2B:
		setNZ(c, c->a &= rd(c, nes, ea));
		c->p = (uint8_t) ((c->p & ~C) | c->a >> 7);
		break;
	case 0x4B:
		c->a = lsr(c, c->a & rd(c, nes, ea));
		break;
	case 0x6B:
		c->a &= rd(c, nes, ea);
		c->a = (uint8_t) (c->a >> 1 | (c->p & C) << 7);
		setNZ(c, c->a);
		c->p = (uint8_t) ((c->p & ~(C | V)) | (c->a >> 6 & 1) | ((c->a >> 6 ^ c->a >> 5) & 1 ? V : 0));
		break;
	case 0x8B:
		setNZ(c, c->a = (c->a | 0xEE) & c->x & rd(c, nes, ea));
		break;
	case 0xAB:
		setNZ(c, c->a = c->x = (c->a | 0xEE) & rd(c, nes, ea));
		break;
	case 0xCB:
		m = rd(c, nes, ea);
		c->p = (uint8_t) ((c->p & ~C) | ((c->a & c->x) >= m ? C : 0));
		setNZ(c, c->x = (uint8_t) ((c->a & c->x) - m));
		break;
	// Shifts and steps, on A or in memory (alone, or with the undocumented second operation)
	case 0x0A:
		c->a = asl(c, c->a);
		break;
	case 0x4A:
		c->a = lsr(c, c->a);
		break;
	case 0x2A:
		c->a = rol(c, c->a);
		break;
	case 0x6A:
		c->a = ror(c, c->a);
		break;
	case 0x06: case 0x0E: case 0x16: case 0x1E:
		wr(c, nes, ea, asl(c, rd(c, nes, ea)));
		break;
	case 0x46: case 0x4E: case 0x56: case 0x5E:
		wr(c, nes, ea, lsr(c, rd(c, nes, ea)));
		break;
	case 0x26: case 0x2E: case 0x36: case 0x3E:
		wr(c, nes, ea, rol(c, rd(c, nes, ea)));
		break;
	case 0x66: case 0x6E: case 0x76: case 0x7E:
		wr(c, nes, ea, ror(c, rd(c, nes, ea)));
		break;
	case 0xE6: case 0xEE: case 0xF6: case 0xFE:
		m = (uint8_t) (rd(c, nes, ea) + 1);
		wr(c, nes, ea, m);
		setNZ(c, m);
		break;
	case 0xC6: case 0xCE: case 0xD6: case 0xDE:
		m = (uint8_t) (rd(c, nes, ea) - 1);
		wr(c, nes, ea, m);
		setNZ(c, m);
		break;
	case 0x03: case 0x07: case 0x0F: case 0x13: case 0x17: case 0x1B: case 0x1F:
		m = asl(c, rd(c, nes, ea));
		wr(c, nes, ea, m);
		setNZ(c, c->a |= m);
		break;
	case 0x23: case 0x27: case 0x2F: case 0x33: case 0x37: case 0x3B: case 0x3F:
		m = rol(c, rd(c, nes, ea));
		wr(c, nes, ea, m);
		setNZ(c, c->a &= m);
		break;
	case 0x43: case 0x47: case 0x4F: case 0x53: case 0x57: case 0x5B: case 0x5F:
		m = lsr(c, rd(c, nes, ea));
		wr(c, nes, ea, m);
		setNZ(c, c->a ^= m);
		break;
	case 0x63: case 0x67: case 0x6F: case 0x73: case 0x77: case 0x7B: case 0x7F:
		m = ror(c, rd(c, nes, ea));
		wr(c, nes, ea, m);
		adc(c, m);
		break;
	case 0xC3: case 0xC7: case 0xCF: case 0xD3: case 0xD7: case 0xDB: case 0xDF:
		m = (uint8_t) (rd(c, nes, ea) - 1);
		wr(c, nes, ea, m);
		compare(c, c->a, m);
		break;
	case 0xE3: case 0xE7: case 0xEF: case 0xF3: case 0xF7: case 0xFB: case 0xFF:
		m = (uint8_t) (rd(c, nes, ea) + 1);
		wr(c, nes, ea, m);
		sbc(c, m);
		break;
	case 0xE8:
		setNZ(c, ++c->x);
		break;
	case 0xC8:
		setNZ(c, ++c->y);
		break;
	case 0xCA:
		setNZ(c, --c->x);
		break;
	case 0x88:
		setNZ(c, --c->y);
		break;
	// Flags
	case 0x18:
		c->p &= (uint8_t) ~C;
		break;
	case 0x38:
		c->p |= C;
		break;
	case 0x58:
		c->p &= (uint8_t) ~I;
		break;
	case 0x78:
		c->p |= I;
		break;
	case 0xB8:
		c->p &= (uint8_t) ~V;
		break;
	case 0xD8:
		c->p &= (uint8_t) ~D;
		break;
	case 0xF8:
		c->p |= D;
		break;
	// Branches, jumps and the stack
	case 0x10: case 0x30: case 0x50: case 0x70: case 0x90: case 0xB0: case 0xD0: case 0xF0: {
		static const uint8_t flags[4] = { N, V, C, Z };
		int8_t offset = (int8_t) rd(c, nes, ea);
		if (!(c->p & flags[op >> 6]) == !(op & 0x20)) {
			uint16_t to = (uint16_t) (c->pc + offset);
			n += (to ^ c->pc) & 0xFF00 ? 2 : 1;
			c->pc = to;
		}
		break;
	}
	case 0x4C:
		c->pc = ea;
		break;
	case 0x6C:
		c->pc = (uint16_t) (rd(c, nes, ea) | rd(c, nes, (uint16_t) ((ea & 0xFF00) | ((ea + 1) & 0xFF))) << 8);
		break;
	case 0x20:
		c->pc--;
		push(c, nes, (uint8_t) (c->pc >> 8));
		push(c, nes, (uint8_t) c->pc);
		c->pc = ea;
		break;
	case 0x60:
		c->pc = pull(c, nes);
		c->pc = (uint16_t) ((c->pc | pull(c, nes) << 8) + 1);
		break;
	case 0x40:
		c->p = (uint8_t) ((pull(c, nes) & ~B) | U);
		c->pc = pull(c, nes);
		c->pc = (uint16_t) (c->pc | pull(c, nes) << 8);
		break;
	case 0x00:
		c->pc++;
		push(c, nes, (uint8_t) (c->pc >> 8));
		push(c, nes, (uint8_t) c->pc);
		push(c, nes, c->p | B | U);
		c->p |= I;
		c->pc = (uint16_t) (rd(c, nes, 0xFFFE) | rd(c, nes, 0xFFFF) << 8);
		break;
	case 0x48:
		push(c, nes, c->a);
		break;
	case 0x08:
		push(c, nes, c->p | B | U);
		break;
	case 0x68:
		setNZ(c, c->a = pull(c, nes));
		break;
	case 0x28:
		c->p = (uint8_t) ((pull(c, nes) & ~B) | U);
		break;
	// Its own
	case 0xC2:
		push(c, nes, c->x);
		break;
	case 0xD2:
		push(c, nes, c->y);
		break;
	case 0x3C:
		setNZ(c, c->x = pull(c, nes));
		break;
	case 0x34:
		setNZ(c, c->y = pull(c, nes));
		break;
	case 0x5A:
		c->bank = c->a;
		break;
	case 0x7A:
		c->a = c->bank;
		break;
	case 0xA7: {
		uint8_t z = rd(c, nes, c->pc++);
		uint16_t base = (uint16_t) (rd(c, nes, z) | rd(c, nes, (uint8_t) (z + 1)) << 8);
		setNZ(c, c->a = flash(nes, f, (uint32_t) c->bank << 16 | (uint32_t) (base + c->y)));
		break;
	}
	case 0xB7:
		setNZ(c, c->a = flash(nes, f, ((uint32_t) c->bank << 16 | fetch16(c, nes)) + c->y));
		break;
	case 0xBF:
		setNZ(c, c->a = flash(nes, f, ((uint32_t) c->bank << 16 | fetch16(c, nes)) + c->x));
		break;
	case 0x62: {
		m = rd(c, nes, ea);
		unsigned sum = m + c->x + (c->p & C);
		c->p &= (uint8_t) ~(N | V | Z | C);
		c->p |= (uint8_t) (!(uint8_t) sum ? Z : sum & 0x80 ? N : 0);
		if (~(m ^ c->x) & (m ^ sum) & 0x80) {
			c->p |= V;
		}
		if (sum > 0xFF) {
			c->p |= C;
		}
		c->x = (uint8_t) sum;
		break;
	}
	case 0x02: case 0x12: case 0x22: case 0x32: case 0x42: case 0x52: case 0x72: case 0x92: case 0xB2: case 0xF2:
		c->jammed = true;
		break;
	// The rest read their operand, if any, and do nothing
	default:
		break;
	}
	return n;
}

void vtSoundWake(struct VtSound* c) {
	c->idle = c->marked = false;
}

void vtSoundControl(struct VtSound* c, struct NES* nes, uint8_t value) {
	vtSoundWake(c);
	bool run = value == 0x0D;
	if (run && !c->running) {
		c->s = (uint8_t) (c->s - 3);
		c->p |= I | U;
		c->irq = c->jammed = false;
		c->bank = 0;
		c->ahead = 0;
		c->pc = (uint16_t) (rd(c, nes, 0xFFFC) | rd(c, nes, 0xFFFD) << 8);
	}
	c->running = run;
}

void vtSoundRun(struct VtSound* c, struct NES* nes, int count, struct VtFlash window) {
	cartLevelsStart(nes, count);
	// Each DAC at a fifth of full scale, as MAME mixes them
	int32_t level = (c->out[0] + c->out[1]) / 5;
	if (!c->running || c->jammed) {
		cartLevelsPut(nes, level, count);
		return;
	}
	// Its cycles in each of the CPU's (12 on NTSC); these counts in 1/65536ths of its cycles
	uint32_t const cpu = nes->region == REGION_NTSC ? 1789773 : nes->region == REGION_PAL ? 1662607 : 1773448;
	uint32_t const ratio = (uint32_t) (((uint64_t) CRYSTAL << 16) / cpu);
	int64_t const want = (int64_t) count * ratio;
	int64_t done = c->ahead;
	int put = 0;
	while (done < want && !c->jammed) {
		// Idle, whole turns pass at once, up to the turn before the timer's tick
		if (c->idle) {
			int64_t turns = (want - done + ((int64_t) c->turn << 16) - 1) / ((int64_t) c->turn << 16);
			if (c->timerControl & 1 && (c->timer - 1) / c->turn < turns) {
				turns = (c->timer - 1) / c->turn;
				c->idle = c->marked = false;
			}
			done += turns * c->turn << 16;
			if (c->timerControl & 1) {
				c->timer -= (int32_t) (turns * c->turn);
			}
			continue;
		}
		uint16_t const from = c->pc;
		int n = step(c, nes, &window);
		done += (int64_t) n << 16;
		// A loop back to where it was with the same registers and nothing written runs the same way
		// again until the timer interrupts it
		c->since = c->since + n < 0x1000 ? c->since + n : 0x1000;
		if (c->pc <= from) {
			uint8_t const now[7] = { (uint8_t) c->pc, (uint8_t) (c->pc >> 8), c->a, c->x, c->y, c->s, c->p };
			if (c->marked && !c->wrote && !memcmp(now, c->mark, sizeof(now)) && !(c->irq && !(c->p & I)) && c->since < 0x1000) {
				c->idle = true;
				c->turn = c->since;
			}
			memcpy(c->mark, now, sizeof(now));
			c->marked = true;
			c->wrote = false;
			c->since = 0;
		}
		if (c->timerControl & 1 && (c->timer -= n) <= 0) {
			int32_t const every = timerCycles(c);
			if (!every) {
				// A period under 8 never ticks; it's looked at again a second on
				c->timer = CRYSTAL;
			}
			while (c->timer <= 0) {
				c->timer += every;
				c->irq |= (c->timerControl & 2) != 0;
			}
		}
		int32_t now = (c->out[0] + c->out[1]) / 5;
		if (now != level) {
			int at = (int) (done / ratio);
			at = at < put ? put : at > count ? count : at;
			cartLevelsPut(nes, level, at - put);
			put = at;
			level = now;
		}
	}
	cartLevelsPut(nes, level, count - put);
	c->ahead = c->jammed ? 0 : (int32_t) (done - want);
}
