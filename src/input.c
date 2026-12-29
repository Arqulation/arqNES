/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "nes.h"

#include "libretro.h"

#include <stddef.h>
#include <string.h>

// What's plugged in besides standard controllers: a Four Score or Famicom 4-player adapter, the Zapper,
// the paddle, the Power Pad, and on the Famicom's expansion port the paddle, the Famicom's Power
// Pad, the keyboards and the devices single games came with; and the microphone on the Famicom's second pad. apu.c shifts out the standard pads'
// serial reports; this gives those reports and the other bits of $4016 and $4017.

static uint8_t padBits(uint8_t pad) {
	// Shifted out from bit 7: A first
	uint8_t out = 0;
	for (int i = 0; i < 8; i++) {
		if (pad & (1 << i)) {
			out |= 0x80 >> i;
		}
	}
	return out;
}

static bool zapperLight(struct NES* nes);

// A port's serial report in 32 bits, the first one read at the top: a pad's 8 bits
// then 1s, or with the Four Score players 1 and 3 (2 and 4), its signature, then 1s. The VS. System's
// Zapper reports 0, 0, 0, 0, 1, 0, light, trigger, then 0s, its light as it is at the strobe (the
// NESdev Wiki's Zapper page and MAME's vsnes.cpp; Mesen too).
uint32_t inputReport(struct NES* nes, int port) {
	const struct InputConfig* in = &nes->input;
	if (in->device[port] == DEVICE_ZAPPER && nes->cart.vs) {
		return 1u << 27 | (zapperLight(nes) ? 1u << 25 : 0) | (in->zapperTrigger ? 1u << 24 : 0);
	}
	if (in->device[port] != DEVICE_PAD) {
		return 0;
	}
	uint8_t pad = nes->pads[port];
	if (nes->board->padLines) {
		pad = nes->board->padLines(nes, port, pad);
	}
	// Two VS. boards wire the pads' fourth bit high (MAME's vsnes.cpp; Mesen too)
	if (nes->cart.vsHardware == 4 || nes->cart.vsHardware == 6) {
		pad |= 0x08;
	}
	if (in->fourScore) {
		uint8_t signature = port ? 0x20 : 0x10;
		return (uint32_t) padBits(pad) << 24 | padBits(in->pads[port]) << 16 | signature << 8 | 0xFF;
	}
	return (uint32_t) padBits(pad) << 24 | (in->padsEndLow ? 0 : 0xFFFFFF);
}

// The protection chips on three VS. boards: two give a sequence of bytes from $5E01 after a $5E00
// read (the tables as FCEUmm's vsuni.c has them; Mesen too), the third answers at four addresses,
// two ways that a read of $5567 switches between (behaviour per FCEUmm)
uint8_t vsProtectionRead(struct NES* nes, uint16_t address) {
	static const uint8_t sequences[2][32] = {
		{ 0x00, 0x00, 0x00, 0x00, 0xB4, 0x00, 0x00, 0x00, 0x00, 0x6F, 0x00, 0x00, 0x00, 0x00, 0x94 },
		{ 0xFF, 0xBF, 0xB7, 0x97, 0x97, 0x17, 0x57, 0x4F, 0x6F, 0x6B, 0xEB, 0xA9, 0xB1, 0x90, 0x94, 0x14,
		  0x56, 0x4E, 0x6F, 0x6B, 0xEB, 0xA9, 0xB1, 0x90, 0xD4, 0x5C, 0x3E, 0x26, 0x87, 0x83, 0x13, 0x00 },
	};
	uint8_t* counter = &nes->inputState.vsCounter;
	if (nes->cart.vsHardware == 3) {
		switch (address) {
		case 0x54FF:
			return 0x05;
		case 0x5678:
			return *counter ? 0x00 : 0x01;
		case 0x578F:
			return *counter ? 0xD1 : 0x89;
		case 0x5567:
			*counter ^= 1;
			return *counter ? 0x37 : 0x3E;
		}
	} else if (address == 0x5E00) {
		*counter = 0;
		return 0;
	} else if (address == 0x5E01) {
		return sequences[nes->cart.vsHardware - 1][(*counter)++ & 31];
	}
	return nes->cpu.openBus;
}

// The paddle's knob as its counter reads it: 9 bits, the 8-bit range per version
static uint16_t knob(const struct NES* nes, bool famicom) {
	int position = nes->inputState.paddle;
	int value = famicom ? 0x4D + position * (0xF2 - 0x4D) / 255 : 0x62 + position * 0xA0 / 255;
	return (uint16_t) ((value & 0xFF) << 1);
}

// The strobe latching the controllers: the serial devices' reports with them
// The Super NES mouse (NESdev Wiki): 8 zeros, the buttons, sensitivity and signature, then how far it
// has moved since the last report, as sign and magnitude. knob holds that, in half counts.
static uint32_t mouseReport(const struct InputState* st, uint8_t sensitivity, uint16_t buttons) {
	static const uint8_t steps[2][8] = { { 0, 1, 2, 3, 8, 10, 12, 21 }, { 0, 1, 4, 9, 12, 20, 24, 28 } };
	uint32_t report = (buttons & 2) << 22 | (buttons & 1) << 22 | (uint32_t) (sensitivity % 3) << 20 | 1u << 16;
	for (int i = 0; i < 2; i++) {
		int const moved = (int16_t) st->knob[i] / 2;
		int size = moved < 0 ? -moved : moved;
		size = sensitivity % 3 ? steps[sensitivity % 3 - 1][size > 7 ? 7 : size] : size > 63 ? 63 : size;
		report |= (uint32_t) (size | (moved < 0 ? 0x80 : 0)) << (i ? 8 : 0);
	}
	return report;
}

// The Subor mouse (NESdev Wiki): left, right, whether there's more to read than the directions, which
// report as a pad's D-pad, then how far across and down
static uint32_t suborMouseReport(struct InputState* st, uint16_t buttons) {
	int const x = (int16_t) st->knob[0], y = (int16_t) st->knob[1];
	uint32_t const across = (uint32_t) (x < 0 ? -x : x) & 0x7F, down = (uint32_t) (y < 0 ? -y : y) & 0x7F;
	// One of the cartridges only takes a button with the third bit set
	bool const more = across > 1 || down > 1 || (buttons & 3);
	uint32_t const first = (buttons & 1) << 7 | (buttons & 2) << 5 | (uint32_t) more << 5
		| (y < 0) << 3 | (y > 0) << 2 | (x < 0) << 1 | (x > 0);
	return first << 24 | across << 16 | down << 8;
}

_Static_assert(offsetof(struct NES, keys) % 4 == 0, "the devices' structures lie in it");
_Static_assert(sizeof(struct UForce) <= 64 && 2 * sizeof(struct Racermate) <= 64 && sizeof(struct BarcodeBattler) <= 64
	&& sizeof(struct Piano) <= 64, "NES.keys is too small for them");

bool inputUsesStore(const struct NES* nes) {
	const struct InputConfig* in = &nes->input;
	for (int port = 0; port < 2; port++) {
		if (in->device[port] >= DEVICE_U_FORCE && in->device[port] <= DEVICE_PIANO) {
			return true;
		}
	}
	return in->expansion == EXPANSION_BARCODE;
}

// The U-Force (nocash's Everynes): a strobe brings its next byte, first whether it has scanned its
// sensors since they were last read, with Select and Start, then if so the eight of them. It scans
// about 10 times a second. Bits read 0 for one.
static void uForceStrobe(struct NES* nes, int port) {
	struct UForce* u = INPUT_STORE(nes, UForce);
	uint32_t const now = (uint32_t) nes->cpu.cycles;
	// Left half read, it starts over
	if (now - u->strobed > 5000) {
		u->step = 0;
	}
	u->strobed = now;
	uint8_t byte;
	if (!u->step || u->step > 8) {
		bool const ready = now - u->scanned >= (uint32_t) clockRateOf(nes) / 10;
		byte = (uint8_t) ((ready ? 0 : 0xFC) | (u->buttons & 3));
		if (ready) {
			u->scanned = now;
		}
		u->step = ready;
	} else {
		uint8_t const near = u->sensors[u->step - 1] & 0x1F;
		// The value, its low bit again, and whether there's something there
		byte = (uint8_t) ~(near << 3 | (near & 1) << 2 | (near ? 2 : 0));
		u->step++;
	}
	nes->inputState.hori[port] = (uint32_t) byte << 24;
}

// The RacerMate trainer's bike (nocash's Everynes): each read of its port passes it OUT0 and brings a
// bit, 24 after a frame's first and 24 more the next frame, which half told by the bit it's passed
// first. Every other bit is the next one's inverse; the rest are the buttons, then a 12-bit value and
// which one it is.
static uint8_t racermateRead(struct NES* nes, int port) {
	struct Racermate* r = INPUT_STORE(nes, Racermate) + port;
	uint32_t const now = (uint32_t) nes->cpu.cycles;
	bool const first = now - r->clocked > 3000;
	r->clocked = now;
	if (first) {
		r->count = 0;
		r->half = nes->inputState.lastWrite & 1;
		if (!r->half) {
			// Speed, power and pulse in turn
			r->index = (uint8_t) (r->index % 3 + 1);
			uint16_t const value = (r->index == 1 ? r->speed : r->index == 2 ? r->power : r->pulse) & 0xFFF;
			// Bit 7 makes the first byte's parity odd, which the game's later versions check
			uint8_t parity = r->buttons & 0x3F;
			parity ^= parity >> 4;
			parity ^= parity >> 2;
			parity ^= parity >> 1;
			r->packet[0] = (uint8_t) ((r->buttons & 0x3F) | (~parity & 1) << 7);
			r->packet[1] = (uint8_t) value;
			r->packet[2] = (uint8_t) (value >> 8 | r->index << 4);
		}
		return 0;
	}
	if (r->count >= 24) {
		return 0;
	}
	int const at = (r->half & 1) * 24 + r->count++;
	uint8_t const bit = r->packet[at >> 4] >> (at >> 1 & 7) & 1;
	return at & 1 ? bit : !bit;
}

int barcodeDigits(const char* text, uint8_t digits[13]) {
	int length = 0;
	for (; *text && length < 13; text++) {
		if (*text >= '0' && *text <= '9') {
			digits[length++] = (uint8_t) (*text - '0');
		}
	}
	if (length == 12 || length == 7) {
		int sum = 0;
		for (int i = 0; i < length; i++) {
			sum += digits[i] * ((i & 1) == (length == 12) ? 3 : 1);
		}
		digits[length++] = (uint8_t) ((10 - sum % 10) % 10);
	}
	return length == 13 || length == 8 ? length : 0;
}

// The Barcode Battler (NESdev Wiki): a scanned code as 20 characters at 1200 baud, 8N1, EAN-8 after
// spaces and the maker's name last
bool barcodeSend(struct NES* nes, const char* text) {
	uint8_t digits[13];
	int const length = barcodeDigits(text, digits);
	if (nes->input.expansion != EXPANSION_BARCODE || !length) {
		return false;
	}
	struct BarcodeBattler* b = INPUT_STORE(nes, BarcodeBattler);
	memcpy(b->text, "             EPOCH\r\n", sizeof(b->text));
	for (int i = 0; i < length; i++) {
		b->text[13 - length + i] = '0' + digits[i];
	}
	b->start = (uint32_t) nes->cpu.cycles;
	b->sending = true;
	return true;
}

// Its line as it's read: 1 for the start bit and zeros
static bool barcodeLine(struct NES* nes) {
	struct BarcodeBattler* b = INPUT_STORE(nes, BarcodeBattler);
	if (!b->sending) {
		return false;
	}
	uint64_t const at = (uint64_t) ((uint32_t) nes->cpu.cycles - b->start) * 1200 / (uint32_t) clockRateOf(nes);
	if (at >= sizeof(b->text) * 10) {
		b->sending = false;
		return false;
	}
	int const bit = (int) (at % 10);
	return bit == 0 || (bit < 9 && !(b->text[at / 10] >> (bit - 1) & 1));
}

// The Miracle Piano (NESdev Wiki, nocash's Everynes): OUT0 up briefly asks for a byte of MIDI, up for
// longer sends one, a bit each time $4016 is read
enum { PIANO_IDLE, PIANO_SEND, PIANO_DONE };
static uint8_t sentBytes[256];
static int sentCount;

int pianoSent(const uint8_t** bytes) {
	int const count = sentCount;
	*bytes = sentBytes;
	sentCount = 0;
	return count;
}

static void pianoQueue(struct Piano* p, const uint8_t* bytes, int count) {
	// A message that doesn't fit is lost whole
	if (p->count + count > (int) sizeof(p->queue)) {
		return;
	}
	for (int i = 0; i < count; i++) {
		p->queue[(p->first + p->count++) % sizeof(p->queue)] = bytes[i];
	}
}

void pianoPlay(struct NES* nes, const uint8_t velocity[PIANO_KEYS], bool pedal, uint8_t panel) {
	struct Piano* p = INPUT_STORE(nes, Piano);
	for (int i = 0; i < PIANO_KEYS; i++) {
		if (!velocity[i] != !(p->held[i >> 3] >> (i & 7) & 1)) {
			p->held[i >> 3] ^= 1 << (i & 7);
			pianoQueue(p, (uint8_t[]) { 0x90, (uint8_t) (PIANO_LOWEST + i), velocity[i] }, 3);
		}
	}
	if (pedal != p->pedal) {
		p->pedal = pedal;
		pianoQueue(p, (uint8_t[]) { 0xB0, 0x40, pedal ? 0x7F : 0 }, 3);
	}
	for (int i = 0; i < 8; i++) {
		if ((p->panel ^ panel) >> i & 1) {
			pianoQueue(p, (uint8_t[]) { 0xF0, 0, 0, 0x42, 1, 1, (uint8_t) (i | (panel >> i & 1) << 3), 0xF7 }, 8);
		}
	}
	p->panel = panel;
}

static void pianoReceived(struct Piano* p, uint8_t byte) {
	static const uint8_t ask[7] = { 0xF0, 0, 0, 0x42, 1, 4, 0xF7 };
	if (sentCount < (int) sizeof(sentBytes)) {
		sentBytes[sentCount++] = byte;
	}
	p->matched = p->matched < 7 && byte == ask[p->matched] ? p->matched + 1 : byte == ask[0];
	if (p->matched == 7) {
		// Its firmware's version, 1.0 the oldest it can be
		p->matched = 0;
		pianoQueue(p, (uint8_t[]) { 0xF0, 0, 0, 0x42, 1, 5, 1, 0, 0xF7 }, 9);
	}
}

static void pianoWrite(struct NES* nes, bool was, bool now) {
	struct Piano* p = INPUT_STORE(nes, Piano);
	uint32_t const elapsed = (uint32_t) nes->cpu.cycles - p->strobed;
	if (p->mode == PIANO_SEND) {
		return;
	}
	if (!was) {
		p->mode = PIANO_IDLE;
		p->strobed = (uint32_t) nes->cpu.cycles;
	} else if (p->mode == PIANO_IDLE && elapsed >= 40) {
		p->mode = PIANO_SEND;
		p->bits = 0;
	} else if (!now) {
		// The first bit says whether a byte follows, inverted. The quicker strobe a pad is read with is none
		// of the piano's.
		uint32_t report = 0;
		if (p->mode == PIANO_IDLE && elapsed >= 9 && p->count) {
			report = 1u << 31 | (uint32_t) (uint8_t) ~p->queue[p->first % sizeof(p->queue)] << 23;
			p->first = (p->first + 1) % sizeof(p->queue);
			p->count--;
		}
		nes->inputState.hori[0] = report;
	}
}

static uint8_t pianoRead(struct NES* nes) {
	struct Piano* p = INPUT_STORE(nes, Piano);
	if (p->mode == PIANO_SEND) {
		p->data = (uint8_t) (p->data << 1 | (nes->inputState.lastWrite & 1));
		if (++p->bits >= 8) {
			p->mode = PIANO_DONE;
			pianoReceived(p, p->data);
		}
		return 0;
	}
	uint8_t const bit = nes->inputState.hori[0] >> 31;
	nes->inputState.hori[0] <<= 1;
	return bit;
}

// The Famicom mahjong controller's rows, the last button read in bit 0 (NESdev Wiki): I to N, A to H, or
// Select, Start and the calls; row 0 is the first two together
static uint8_t mahjongRow(const struct NES* nes, int row) {
	static const uint16_t panel[3][8] = {
		{ RETROK_i, RETROK_j, RETROK_k, RETROK_l, RETROK_m, RETROK_n },
		{ RETROK_a, RETROK_b, RETROK_c, RETROK_d, RETROK_e, RETROK_f, RETROK_g, RETROK_h },
		{ 0, 0, RETROK_LCTRL, RETROK_LALT, RETROK_SPACE, RETROK_LSHIFT, RETROK_z },
	};
	if (!row) {
		return mahjongRow(nes, 1) | mahjongRow(nes, 2);
	}
	// Select and Start are the pad's
	uint8_t pressed = row == 3 ? (nes->pads[0] & 0x0C) >> 2 : 0;
	for (int i = 0; i < 8; i++) {
		uint16_t const key = panel[row - 1][i];
		if (key && ((nes->keys[key >> 3] >> (key & 7)) & 1)) {
			pressed |= 1 << i;
		}
	}
	return pressed;
}

void inputLatch(struct NES* nes) {
	const struct InputConfig* in = &nes->input;
	struct InputState* st = &nes->inputState;
	for (int port = 0; port < 2; port++) {
		// Players 3 and 4 on D1, as Famicom adapters give them. The tablet is read with the strobe high, so
		// its report stays.
		if (in->expansion != EXPANSION_TABLET && in->device[port] != DEVICE_U_FORCE && in->device[port] != DEVICE_PIANO) {
			st->hori[port] = (uint32_t) padBits(in->pads[port]) << 24 | 0xFFFFFF;
		}
		if (in->device[port] == DEVICE_PADDLE) {
			st->knob[port] = knob(nes, false);
		}
		if (in->device[port] == DEVICE_POWER_PAD) {
			// Buttons 2, 1, 5, 9, 6, 10, 11, 7 and 4, 3, 12, 8, first at the top
			static const uint8_t low[8] = { 2, 1, 5, 9, 6, 10, 11, 7 }, high[4] = { 4, 3, 12, 8 };
			st->powerLow[port] = st->powerHigh[port] = 0;
			for (int i = 0; i < 8; i++) {
				st->powerLow[port] |= ((in->powerPad >> (low[i] - 1)) & 1) << (7 - i);
			}
			for (int i = 0; i < 4; i++) {
				st->powerHigh[port] |= ((in->powerPad >> (high[i] - 1)) & 1) << (7 - i);
			}
			st->powerHigh[port] |= 0x0F;
		}
		if (in->device[port] == DEVICE_MOUSE) {
			st->hori[port] = mouseReport(st, st->powerLow[port], in->powerPad);
			st->vtHigh = 1;
		}
		if (in->device[port] == DEVICE_SUBOR_MOUSE) {
			st->hori[port] = suborMouseReport(st, in->powerPad);
			st->vtHigh = 1;
		}
	}
	switch (in->expansion) {
	case EXPANSION_PADDLE:
		st->knob[1] = knob(nes, true);
		break;
	case EXPANSION_PARTY_TAP:
		st->hori[1] = in->powerPad & 0x3F;
		break;
	case EXPANSION_PACHINKO:
		// Its own pad, a 1, then the dial's 7 bits inverted, the high one first
		st->hori[0] = (uint32_t) padBits(nes->pads[0]) << 24 | 1u << 23 | (uint32_t) (~st->paddle & 0x7F) << 16 | 0xFFFF;
		break;
	case EXPANSION_MAHJONG:
		st->hori[1] = (uint32_t) mahjongRow(nes, st->lastWrite >> 1 & 3) << 24 | 0xFFFFFF;
		break;
	case EXPANSION_BIKE:
		st->powerLow[1] = (uint8_t) in->powerPad;
		st->powerHigh[1] = (uint8_t) (in->powerPad >> 8);
		break;
	}
}

// How many lines the Zapper's photodiode stays on after the beam passes a color: about 26 for white,
// 24 for light gray and the light colors, 19 for dark gray and the mid colors, none for the dark
// colors and black (measured with the Zap Ruder test ROM, per the nesdev wiki)
static int lightLines(uint8_t color) {
	int const hue = color & 0x0F, level = color >> 4;
	if (hue >= 0x0E || (hue == 0x0D && level < 2)) {
		return 0;
	}
	if (hue == 0 || hue == 0x0D) {
		// The grays: $00 and $2D dark, $10 and $3D light, $20 and $30 white
		return level >= 2 && hue == 0 ? 26 : (level == 1 || level == 3) ? 24 : 19;
	}
	return level >= 2 ? 24 : level == 1 ? 19 : 0;
}

const uint16_t vsPalettes[5][64] = {
#include "vs-palettes.inc"
};

// The same for a color an RP2C04 shows, which has the RGB PPU's colors in another order and some of its
// own: by how bright it is, as bright as those above
static int lightLinesOf(const struct NES* nes, uint8_t color) {
	int const ppu = nes->cart.vsPpu;
	if (!nes->cart.vs || ppu < 2 || ppu > 5) {
		return lightLines(color);
	}
	uint16_t const c = vsPalettes[ppu - 1][color];
	int const luma = 299 * (c >> 6 & 7) + 587 * (c >> 3 & 7) + 114 * (c & 7);
	return luma >= 6900 ? 26 : luma >= 2890 ? 24 : luma >= 1970 ? 19 : 0;
}

// The Zapper's photodiode: light while the beam is within that many lines past a pixel near the aim
// (it sees nothing off the screen)
static bool zapperLight(struct NES* nes) {
	const struct InputConfig* in = &nes->input;
	if (in->zapperX < 0 || in->zapperY < 0) {
		return false;
	}
	nesPpuSync(nes);
	int line = nes->ppu.scanline, dot = nes->ppu.dot;
	int y = in->zapperY, x = in->zapperX;
	if (line < y - 2 || line - y >= 28) {
		return false;
	}
	for (int dy = -2; dy <= 2; dy++) {
		for (int dx = -2; dx <= 2; dx++) {
			int px = x + dx, py = y + dy;
			// Pixels the beam hasn't drawn yet this frame still hold the last one's
			if (px < 0 || px > 255 || py < 0 || py > 239 || py > line || (py == line && px + 5 > dot)) {
				continue;
			}
			if (line - py < lightLinesOf(nes, nes->frameBuffer[py * NES_WIDTH + px] & 0x3F)) {
				return true;
			}
		}
	}
	return false;
}

uint8_t inputNoise(struct NES* nes) {
	uint64_t z = nes->cpu.cycles * 0x9E3779B97F4A7C15ull;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return (uint8_t) ((z ^ (z >> 31)) >> 24);
}

uint8_t inputExtraPins(struct NES* nes, int port) {
	uint8_t b = nes->extraButtons;
	switch (nes->input.expansion) {
	case EXPANSION_VT_PINBALL:
		// Nudge (X) on pin 15
		return port && (b & 1) ? 0x80 : 0;
	case EXPANSION_VT_BUTTONS:
		// Buttons 3, 5 and 4 (X, L, Y) on pins 12, 14 and 15, low when pressed; the other pins high
		return port ? (uint8_t) ~((b & 1) << 4 | (b & 4) << 4 | (b & 2) << 6) : 0xFF;
	case EXPANSION_VT_SWITCHES: {
		// X on pin 0, low when pressed; switches on pins 1-7, the difficulty slider on 5-6 the cart
		// jumper's (3 easy, 2 normal, 1 or 0 hard), the others off (high)
		nes->hasJumper = true;
		int slider = nes->jumper >= 0 ? nes->jumper & 3 : 2;
		return port ? 0 : (uint8_t) (0x9E | slider << 5 | !(b & 1));
	}
	case EXPANSION_VT_MOTION:
		return port ? inputNoise(nes) : 0;
	}
	return 0;
}

// A plug-and-play handheld's keypad, read through a Family BASIC keyboard's matrix (key = row * 8 +
// column): directions, OK (A), pause (Start) and two action buttons (B, Y), each at two keys
static bool vtKeypad(struct NES* nes, int key) {
	uint8_t pad = nes->pads[0];
	switch (key) {
	case 0: return pad & 0x08;
	case 24: return pad & 0x40;
	case 27: return pad & 0x80;
	case 29: case 69: return pad & 0x02;
	case 30: return pad & 0x20;
	case 53: case 61: return nes->extraButtons & 2;
	case 56: return pad & 0x10;
	case 62: return pad & 0x01;
	}
	return false;
}

// The VT pinball's plunger, pulled back by Down: low for as many reads as it's pulled (128 at most),
// then high for 5
static uint8_t vtPlunger(struct NES* nes) {
	struct InputState* st = &nes->inputState;
	int pulled = nes->pads[0] & 0x20 ? 0x80 : 0;
	st->vtCount++;
	if (st->vtHigh ? st->vtCount == 5 : st->vtCount >= pulled) {
		st->vtHigh = !st->vtHigh;
		st->vtCount = 0;
	}
	return st->vtHigh;
}

// The mahjong panel's keys in a row, by bit: tiles A-N on their letters, Kan left Ctrl, Pon left Alt,
// Chi space, Reach left Shift, Ron Z; Start (N) and Select on controller 1 too
static uint8_t vtMahjongRow(struct NES* nes, int row) {
	static const uint16_t panel[10][8] = {
		{ 0, RETROK_b, RETROK_a, RETROK_LCTRL, 0, RETROK_z },
		{ 0, RETROK_LSHIFT, RETROK_n },
		{ 0 },
		{ 0, RETROK_d, RETROK_g, 0, 0, RETROK_j },
		{ 0 },
		{ RETROK_l, 0, 0, 0, 0, RETROK_LALT },
		{ 0, 0, RETROK_f, RETROK_h, 0, 0, 0, RETROK_e },
		{ 0, 0, 0, 0, 0, RETROK_k },
		{ 0, RETROK_c, RETROK_i, 0, 0, RETROK_m, 0, RETROK_SPACE },
		{ 0 },
	};
	uint8_t pressed = row == 1 && (nes->pads[0] & 0x08) ? 0x04 : row == 8 && (nes->pads[0] & 0x04) ? 0x01 : 0;
	for (int i = 0; i < 8; i++) {
		uint16_t key = panel[row][i];
		if (key && ((nes->keys[key >> 3] >> (key & 7)) & 1)) {
			pressed |= 1 << i;
		}
	}
	return pressed;
}

// The Subor keyboard: 13 rows of 8 keys, read as the Famicom's is, four at a time and low when pressed
// (the matrix as MAME's suborkey.cpp has it)
static uint8_t suborKeys(const struct NES* nes) {
	static const uint16_t matrix[13][8] = {
		{ RETROK_4, RETROK_g, RETROK_f, RETROK_c, RETROK_F2, RETROK_e, RETROK_5, RETROK_v },
		{ RETROK_2, RETROK_d, RETROK_s, RETROK_END, RETROK_F1, RETROK_w, RETROK_3, RETROK_x },
		{ RETROK_INSERT, RETROK_BACKSPACE, RETROK_PAGEDOWN, RETROK_RIGHT, RETROK_F8, RETROK_PAGEUP, RETROK_DELETE, RETROK_HOME },
		{ RETROK_9, RETROK_i, RETROK_l, RETROK_COMMA, RETROK_F5, RETROK_o, RETROK_0, RETROK_PERIOD },
		{ RETROK_RIGHTBRACKET, RETROK_RETURN, RETROK_UP, RETROK_LEFT, RETROK_F7, RETROK_LEFTBRACKET, RETROK_BACKSLASH, RETROK_DOWN },
		{ RETROK_q, RETROK_CAPSLOCK, RETROK_z, RETROK_TAB, RETROK_ESCAPE, RETROK_a, RETROK_1, RETROK_LCTRL },
		{ RETROK_7, RETROK_y, RETROK_k, RETROK_m, RETROK_F4, RETROK_u, RETROK_8, RETROK_j },
		{ RETROK_MINUS, RETROK_SEMICOLON, RETROK_QUOTE, RETROK_SLASH, RETROK_F6, RETROK_p, RETROK_EQUALS, RETROK_LSHIFT },
		{ RETROK_t, RETROK_h, RETROK_n, RETROK_SPACE, RETROK_F3, RETROK_r, RETROK_6, RETROK_b },
		{ 0 },
		{ 0, RETROK_KP4, RETROK_KP7, RETROK_F11, RETROK_F12, RETROK_KP1, RETROK_KP2, RETROK_KP8 },
		{ RETROK_KP_MINUS, RETROK_KP_PLUS, RETROK_KP_MULTIPLY, RETROK_KP9, RETROK_F10, RETROK_KP5, RETROK_KP_DIVIDE, RETROK_NUMLOCK },
		{ RETROK_BACKQUOTE, RETROK_KP6, 0, 0, RETROK_F9, RETROK_KP3, RETROK_KP_PERIOD, RETROK_KP0 },
	};
	const struct InputState* st = &nes->inputState;
	uint8_t bits = 0x1E;
	for (int i = 0; i < 4; i++) {
		uint16_t const key = st->keyboardRow < 13 ? matrix[st->keyboardRow][(st->keyboardColumn ? 4 : 0) + i] : 0;
		if (key && ((nes->keys[key >> 3] >> (key & 7)) & 1)) {
			bits &= ~(2 << i);
		}
	}
	return bits;
}

// Bits 1-4 of a $4016 ($4017) read (bit 0 too for the ports' other serial devices and the VT pinball and mahjong panel, read whole); a
// read also clocks the devices with serial reports
uint8_t inputBits(struct NES* nes, int port) {
	const struct InputConfig* in = &nes->input;
	struct InputState* st = &nes->inputState;
	uint8_t bits = 0;
	switch (in->device[port]) {
	case DEVICE_ZAPPER:
		// The VS. System's sends its report through bit 0 instead
		if (!nes->cart.vs) {
			bits |= (zapperLight(nes) ? 0 : 0x08) | (in->zapperTrigger ? 0x10 : 0);
		}
		break;
	case DEVICE_PADDLE:
		// Inverted, most significant bit first; the button straight through
		bits |= ((~st->knob[port] >> 8) & 1) << 4 | (in->paddleButton ? 0x08 : 0);
		st->knob[port] = (uint16_t) ((st->knob[port] << 1) & 0x1FF);
		break;
	case DEVICE_POWER_PAD:
		bits |= (st->powerLow[port] >> 7) << 3 | (st->powerHigh[port] >> 7) << 4;
		st->powerLow[port] = (uint8_t) (st->powerLow[port] << 1 | 1);
		st->powerHigh[port] = (uint8_t) (st->powerHigh[port] << 1 | 1);
		break;
	case DEVICE_MOUSE:
		// A read with the strobe high changes its sensitivity; the first one after it takes the movement
		if (nes->apu.strobe) {
			st->powerLow[port] = (uint8_t) ((st->powerLow[port] + 1) % 3);
		} else if (st->vtHigh) {
			st->vtHigh = 0;
			st->knob[0] = (uint16_t) ((int16_t) st->knob[0] % 2);
			st->knob[1] = (uint16_t) ((int16_t) st->knob[1] % 2);
		}
		bits |= st->hori[port] >> 31;
		st->hori[port] = st->hori[port] << 1 | 1;
		break;
	case DEVICE_SUBOR_MOUSE:
		if (!nes->apu.strobe && st->vtHigh) {
			st->vtHigh = 0;
			st->knob[0] = st->knob[1] = 0;
		}
		// Falls through
	case DEVICE_U_FORCE:
		bits |= st->hori[port] >> 31;
		st->hori[port] <<= 1;
		break;
	case DEVICE_RACERMATE:
		bits |= racermateRead(nes, port);
		break;
	case DEVICE_PIANO:
		bits |= port ? 0 : pianoRead(nes);
		break;
	}
	switch (in->expansion) {
	case EXPANSION_HORI:
		bits |= (st->hori[port] >> 31) << 1;
		st->hori[port] = st->hori[port] << 1 | 1;
		break;
	case EXPANSION_PADDLE:
		if (port) {
			bits |= ((~st->knob[1] >> 8) & 1) << 1;
			st->knob[1] = (uint16_t) ((st->knob[1] << 1) & 0x1FF);
		} else {
			bits |= in->paddleButton ? 0x02 : 0;
		}
		break;
	case EXPANSION_MAT:
		if (port) {
			// The selected rows' buttons, by column, low when pressed
			uint8_t columns = 0;
			for (int row = 0; row < 3; row++) {
				if (!(st->lastWrite & (4 >> row))) {
					columns |= (in->powerPad >> (row * 4)) & 0x0F;
				}
			}
			for (int column = 0; column < 4; column++) {
				bits |= ((columns >> column) & 1 ? 0 : 1) << (4 - column);
			}
		}
		break;
	case EXPANSION_KEYBOARD:
	case EXPANSION_VT_KEYPAD:
		if (port && st->keyboardEnable) {
			bits |= 0x1E;
			if (st->keyboardRow < 9) {
				static const uint16_t matrix[9][8] = {
					{ RETROK_RIGHTBRACKET, RETROK_LEFTBRACKET, RETROK_RETURN, RETROK_F8, RETROK_END, RETROK_BACKSLASH,
						RETROK_RSHIFT, RETROK_RALT },
					{ RETROK_SEMICOLON, RETROK_QUOTE, RETROK_BACKQUOTE, RETROK_F7, RETROK_EQUALS, RETROK_MINUS,
						RETROK_SLASH, RETROK_RCTRL },
					{ RETROK_k, RETROK_l, RETROK_o, RETROK_F6, RETROK_0, RETROK_p, RETROK_COMMA, RETROK_PERIOD },
					{ RETROK_j, RETROK_u, RETROK_i, RETROK_F5, RETROK_8, RETROK_9, RETROK_n, RETROK_m },
					{ RETROK_h, RETROK_g, RETROK_y, RETROK_F4, RETROK_6, RETROK_7, RETROK_v, RETROK_b },
					{ RETROK_d, RETROK_r, RETROK_t, RETROK_F3, RETROK_4, RETROK_5, RETROK_c, RETROK_f },
					{ RETROK_a, RETROK_s, RETROK_w, RETROK_F2, RETROK_3, RETROK_e, RETROK_z, RETROK_x },
					{ RETROK_LCTRL, RETROK_q, RETROK_ESCAPE, RETROK_F1, RETROK_2, RETROK_1, RETROK_LALT, RETROK_LSHIFT },
					{ RETROK_LEFT, RETROK_RIGHT, RETROK_UP, RETROK_HOME, RETROK_INSERT, RETROK_BACKSPACE, RETROK_SPACE,
						RETROK_DOWN },
				};
				const uint16_t* keys = &matrix[st->keyboardRow][st->keyboardColumn ? 4 : 0];
				for (int i = 0; i < 4; i++) {
					uint16_t key = keys[i];
					if (((nes->keys[key >> 3] >> (key & 7)) & 1)
						|| (in->expansion == EXPANSION_VT_KEYPAD && vtKeypad(nes, st->keyboardRow * 8 + (st->keyboardColumn ? 4 : 0) + i))) {
						bits &= ~(0x10 >> i);
					}
				}
			}
		}
		break;
	case EXPANSION_SUBOR_KEYBOARD:
		if (port) {
			bits |= suborKeys(nes);
		}
		break;
	case EXPANSION_HYPER_SHOT:
		// Player 1's Run and Jump, then player 2's, each pair on while its line is low
		if (port) {
			bits |= (st->lastWrite & 2 ? 0 : in->powerPad & 3) << 1 | (st->lastWrite & 4 ? 0 : in->powerPad & 0x0C) << 1;
		}
		break;
	case EXPANSION_PUNCHING_BAG:
		// Left hook, right move, left move, right hook, then left jab, body, right jab, straight; low when hit
		if (port) {
			bits |= (~in->powerPad >> (st->lastWrite & 2 ? 4 : 0) & 0x0F) << 1;
		}
		break;
	case EXPANSION_PARTY_TAP:
		// Buttons 1 to 3, 4 to 6, then what tells the game it's there
		if (port) {
			bits |= (st->hori[1] & 7) << 2;
			st->hori[1] = st->hori[1] >> 3 | 5 << 3;
		}
		break;
	case EXPANSION_PACHINKO:
		if (!port) {
			bits |= st->hori[0] >> 31 << 1;
			st->hori[0] = st->hori[0] << 1 | 1;
		}
		break;
	case EXPANSION_MAHJONG:
		if (port) {
			bits |= st->hori[1] >> 31 << 1;
			st->hori[1] = st->hori[1] << 1 | 1;
		}
		break;
	case EXPANSION_TABLET:
		// Bit 2 is low once the advance line is seen high, bit 3 the report's bit inverted
		if (port && (st->lastWrite & 1)) {
			bits |= (st->lastWrite & 2 ? 0 : 0x04) | (st->hori[1] >> 18 & 1 ? 0 : 0x08);
		}
		break;
	case EXPANSION_BIKE:
		if (port) {
			bits |= (st->powerLow[1] & 1) << 3 | (st->powerHigh[1] & 1) << 4;
			st->powerLow[1] >>= 1;
			st->powerHigh[1] >>= 1;
		}
		break;
	case EXPANSION_BARCODE:
		if (port) {
			bits |= barcodeLine(nes) << 2;
		}
		break;
	case EXPANSION_VT_SENSOR:
		if (port) {
			bits |= inputNoise(nes) & 0x18;
		}
		break;
	case EXPANSION_VT_PINBALL:
		// Plunger and Select on $4016; Start, the flippers (B or Left, A or Right), a bit following
		// $4016's bit 2 inverted and one MAME leaves to chance on $4017
		if (port) {
			uint8_t pad = nes->pads[0];
			bits |= (pad >> 3 & 1) | (pad & 0x42 ? 2 : 0) | (pad & 0x81 ? 4 : 0) | (st->lastWrite & 4 ? 0 : 8)
				| (inputNoise(nes) & 0x10);
		} else {
			bits |= vtPlunger(nes) | (nes->pads[0] & 0x04) >> 1;
		}
		break;
	case EXPANSION_VT_MAHJONG:
		// The selected row's keys, low when pressed: its first four with $4016's bit 1 low, else its last
		if (port) {
			uint8_t keys = st->vtCount < 10 ? (uint8_t) ~vtMahjongRow(nes, st->vtCount) : 0xFF;
			bits |= st->lastWrite & 2 ? (keys & 0xF0) >> 3 : (keys & 0x0F) << 1;
		}
		break;
	}
	// The Famicom's second pad has a microphone
	if (!port && in->mic) {
		bits |= 0x04;
	}
	// The VS. System's cabinet: service button, DIP switches 1-2 and coins on $4016, switches 3-8
	// on $4017
	if (nes->cart.vs) {
		if (port) {
			bits |= in->vsDip & 0xFC;
		} else {
			bits |= in->vsService << 2 | (in->vsDip & 3) << 3 | in->vsCoin[0] << 5 | in->vsCoin[1] << 6 | nes->vsSub << 7;
		}
	}
	return bits;
}

// A $4016 write: the keyboard's row and column, the Famicom Power Pad's rows, a VS. System's banks
void inputWrite(struct NES* nes, uint8_t value) {
	struct InputState* st = &nes->inputState;
	if (nes->board->out) {
		nes->board->out(nes, value);
	}
	// A VS. DualSystem: bit 1 low raises the other board's IRQ (MAME's vsnes.cpp), and the main
	// board's gives the shared RAM to the second (as Mesen has it; no other source says)
	if (nes->dual && ((st->lastWrite ^ value) & 2)) {
		nesSetIrq(nes->dual, IRQ_DUAL, !(value & 2));
		nes->dual->quietBudget = nes->dual->quietGranted = 0;
		if (!nes->vsSub) {
			nes->vsRamAccess = value & 2;
			nes->dual->vsRamAccess = !(value & 2);
		}
	}
	if (nes->input.expansion == EXPANSION_KEYBOARD || nes->input.expansion == EXPANSION_VT_KEYPAD) {
		if (value & 1) {
			st->keyboardRow = 0;
			st->keyboardColumn = false;
		} else if (st->keyboardColumn && !(value & 2)) {
			st->keyboardRow = (uint8_t) ((st->keyboardRow + 1) % 10);
		}
		st->keyboardColumn = value & 2;
		st->keyboardEnable = value & 4;
	}
	// The Subor keyboard listens while bit 2 is high
	if (nes->input.expansion == EXPANSION_SUBOR_KEYBOARD && (value & 4)) {
		if (st->keyboardColumn && !(value & 2)) {
			st->keyboardRow = (uint8_t) ((st->keyboardRow + 1) % 13);
		}
		st->keyboardColumn = value & 2;
		if (value & 1) {
			st->keyboardRow = 0;
		}
	}
	// The drawing tablet (NESdev Wiki): the strobe low takes the stylus's place, touch and the bar, bit 1
	// rising brings the next of their 18 bits
	if (nes->input.expansion == EXPANSION_TABLET) {
		if (!(value & 1)) {
			const struct InputConfig* in = &nes->input;
			uint32_t const x = (uint32_t) (in->zapperX < 0 ? 0 : in->zapperX) * 240 / 256, y = (uint32_t) (in->zapperY < 0 ? 0 : in->zapperY) * 256 / 240;
			st->hori[1] = (x & 0xFF) << 10 | (y & 0xFF) << 2 | in->zapperTrigger << 1 | in->paddleButton;
		} else if ((value & 2) && !(st->lastWrite & 2)) {
			st->hori[1] <<= 1;
		}
	}
	if (nes->input.device[0] == DEVICE_PIANO) {
		pianoWrite(nes, st->lastWrite & 1, value & 1);
	}
	for (int port = 0; port < 2; port++) {
		if (nes->input.device[port] == DEVICE_U_FORCE && (st->lastWrite & 1) && !(value & 1)) {
			uForceStrobe(nes, port);
		}
	}
	// The mahjong panel: bit 0 high selects its first row, bit 1 falling the next
	if (nes->input.expansion == EXPANSION_VT_MAHJONG) {
		if (value & 1) {
			st->vtCount = 0;
		} else if (!(value & 2) && (st->lastWrite & 2)) {
			st->vtCount++;
		}
	}
	st->lastWrite = value;
}
