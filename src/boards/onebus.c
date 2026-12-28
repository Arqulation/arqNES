/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"
#include "vtsound.h"

// V.R. Technology's VT02/VT03 "OneBus" (256): an NES on one chip whose program and pattern data share
// one flash. Bank registers at $4100-$410B, pattern banks at $2012-$201A, MMC3-like writes at
// $8000-$FFFF and a line timer IRQ. VT03's 16-colour tiles and 12-bit colours are drawn over each line
// the PPU has finished. See docs/notes/vt.md.

struct OneBus {
	uint8_t r41[12];
	// $2010-$201F
	uint8_t r20[16];
	int16_t timer;
	uint8_t running;  // 1: counts, 2: ran out with rendering off and nothing written to it since
	bool irqOn;
	// $4034, the palette ($3F00-$3F7F colours' low bytes, $3F80-$3FFF their high ones), and where the
	// line being drawn started
	uint8_t dma;
	uint8_t palette[256];
	uint16_t lineV;
	uint8_t lineX;
	int16_t lineAt;
	// A VT369's: $2008, $2020-$2024, $2040-$2049, $2050, the multiplier and divider ($4130-$4137),
	// $410C-$41FF as last written, and the new DMA's low source byte ($4024)
	uint8_t r2008, r202x[5], r204x[10], r2050;
	uint8_t alu[8];
	uint8_t r41x[256];
	uint8_t dmaLow;
	struct VtSound sound;
	// Whether the LCD as $2040-$2049 set it up at the last $2049 write shows a window of the picture
	uint8_t lcd;
	// A VT32's: $411D (bits 0-1 its MMC1, UNROM or CNROM mode, bit 2 CHR RAM), $4242 (bit 0 CHR RAM too),
	// $4132 and $4134, the MMC1 mode's shift register, control and program bank, and whether $411E has
	// the pattern data's bits swapped
	uint8_t r411d, r4242, r4132, r4134;
	uint8_t mmc1Shift, mmc1Control, mmc1Prg;
	bool chrSwap;
	// The flash's top address bits a VT32's or VT42xx's $412C lines drive, in KB
	uint16_t outer;
	// The header's $412C wiring and whether the chip is a VT32, kept at reset and load for the fetches
	uint8_t wiring;
	bool isVt32;
	// A VT369's lines on the flash's top address bits (vt369Bank())
	uint8_t bank;
	// A chip on a VT369's ports (vt369Protection()): the bits clocked in, how many, the answer being
	// shifted out (or the serial ROM's next bit), and its lines
	uint8_t protection;
	struct {
		uint32_t command;
		uint8_t bits, answer, late;
		bool answering, out, clock, select;
	} chip;
	// An ILI9335 LCD controller on the GPIO pins (vt369Lcd()): the register index written, and which byte
	// of a register's two the next read gives
	uint16_t lcdIndex;
	bool lcdLow;
	// A 24C04 serial EEPROM's lines (vt369Eeprom()): its mode, the byte coming in, bits counted, the
	// address and its lines
	struct {
		uint16_t address;
		uint8_t mode, next, data, count;
		bool scl, sda, out;
	} ee;
	// A VT02's or VT03's extra I/O ports: $410D (per port, bit 0 output and bit 1 enabled) and the
	// outputs as last written to $410E-$410F
	uint8_t r410d, extraOut[2];
	// A drawing pad's ADC0832 (drawingAdc()): the command clocked in, the conversion shifted out, clocks
	// since the start bit, and its lines
	struct {
		uint8_t command, value, count;
		bool clock, out;
	} adc;
	// An HD44780 text LCD (textLcd()): its display RAM, the address, its E line and R/W while E was high
	struct {
		char ram[0x80];
		uint8_t address;
		bool enable, read;
	} text;
	// A VT32's two sample voices (pcmRun()): the flash byte each plays next, CPU cycles until it, and the
	// output level; $4032, $4035 and $4036 as written
	struct {
		uint32_t address;
		uint16_t wait;
		int8_t level;
		bool playing;
	} pcm[2];
	uint8_t pcmRate, pcmHigh[2];
	// The same lines as outer while the chip reads pattern data, where they're the board's own
	uint16_t outerChr;
	// Each sample voice's 4-bit form: its level (12 bits), step, how many of the last bytes were 0, and
	// whether it plays that form and is at a byte's second half
	struct {
		int16_t level;
		uint8_t step, zeros;
		bool on, half;
	} adpcm[2];
};

#define OB STATE(OneBus)
// The last of the 4-bit samples' steps (adpcmNext())
#define ADPCM_LAST 56
_Static_assert(sizeof(struct OneBus) <= sizeof(((struct NES*) 0)->boardState), "OneBus fits the board state");

// A VT369's extended palette ($3C00-$3FFF in the new modes) and OAM's second 256 bytes, in work RAM
// after its internal ROM; a board's 24C04 EEPROM after the sound CPU's RAM
enum { EXT_PALETTE = 0x4000, EXT_OAM = 0x4400, EEPROM = 0x7000 };

// The scrambled chips by NES 2.0 submapper (1 Waixing VT03, 2 Power Joy, 3 Zechess/Hummer, 4 Sports,
// 5 Waixing VT02): the bank of $2012-$2017 each of those addresses reaches, the one each of MMC3's
// commands 0-5 reaches ($2012-$2017 as 2-7), and whether $4107 and $4108 (and commands 6 and 7) swap
static const uint8_t ppuOrder[6][6] = {
	{ 0, 1, 2, 3, 4, 5 }, { 1, 0, 5, 4, 3, 2 }, { 0, 1, 2, 3, 4, 5 }, { 5, 4, 3, 2, 0, 1 }, { 2, 5, 0, 4, 3, 1 },
	{ 1, 0, 5, 4, 3, 2 },
};
static const uint8_t mmc3Order[6][6] = {
	{ 6, 7, 2, 3, 4, 5 }, { 5, 4, 3, 2, 7, 6 }, { 6, 7, 2, 3, 4, 5 }, { 6, 7, 2, 3, 4, 5 }, { 6, 7, 2, 3, 4, 5 },
	{ 6, 7, 2, 3, 4, 5 },
};

// A VT09 or later chip: 4 KB of CPU RAM, and DMA to the palette alike in NTSC and PAL
static bool vt09(const struct NES* nes) {
	return nes->cart.nes2 && (nes->cart.header[7] & 3) == 3 && (nes->cart.header[13] & 0x0F) >= 8 &&
		(nes->cart.header[13] & 0x0F) <= 10;
}

// A VT369 (NES 2.0 extended console type 10)
static bool vt369(const struct NES* nes) {
	return nes->cart.nes2 && (nes->cart.header[7] & 3) == 3 && (nes->cart.header[13] & 0x0F) == 10;
}

// A VT02 or VT03 board with 64 KB of RAM on the bus at 1 MB, kept in the work RAM's second 64 KB
static bool busRam(const struct NES* nes) {
	return !vt09(nes) && nes->cart.wramSize == 0x20000;
}

static uint8_t* busRamPage(struct NES* nes, uint32_t page) {
	return busRam(nes) && (page & ~0x3Fu) == 0x400 ? nes->cart.wram + 0x10000 + ((page & 0x3F) << 10) : NULL;
}

// A VT32 (NES 2.0 extended console type 9)
static bool vt32(const struct NES* nes) {
	return nes->cart.nes2 && (nes->cart.header[7] & 3) == 3 && (nes->cart.header[13] & 0x0F) == 9;
}

// A VT32's or VT42xx's $412C, by our use of NES 2.0 byte 13's high nibble: 1 none of its lines on the
// flash, 2 bit 0 on A25, 3 bit 2 on A24, 4 bit 1 on A24, 5 bits 0 and 1 on A25 and A24, 6 none on the
// flash and its pin 2 an input tied high, 7 bit 0 on A25 for the program and bit 1 for the pattern data;
// 0 no $412C
static int lines(const struct NES* nes) {
	return vt09(nes) && !vt369(nes) ? nes->cart.header[13] >> 4 : 0;
}

// What a VT369's board wires to its ports, by the same nibble: the flash past what the chip's own addresses
// reach, 1 $4152's bit 0 on A25, 2 $411E's, 3 $41E6's bits 0-1 on A25-A26, 4 port $4139's bit 1 on A24;
// or a protection chip, 5 on $4152 (bit 0 clock, bit 1 data out) and $4153 (bit 1 in), 6 on $414A (bit 5
// clock, bit 4 data) and $414B (bit 4); or a serial ROM, 7 on $4152 (bit 3 clock, bit 4 select, low, bit
// 5 data out) and $4153 (bit 5 in), 8 on port $4139 (bit 1 clock, inverted, bit 2 select, bit 3 data)
static int vt369Bank(const struct NES* nes) {
	if (!vt369(nes)) {
		// A VT32's or VT42xx's 16 MB flash, with CHR RAM past it
		return vt09(nes) && nes->cart.prgSize == 0x1000000 ? 6 : 0;
	}
	int board = nes->cart.header[13] >> 4;
	// The fourth protection chip's board also has A24 on $410F bit 5
	return board <= 4 ? board : board == 8 ? 5 : board == 11 ? 7 : board == 12 ? 8 : 0;
}

static int vt369Protection(const struct NES* nes) {
	int board = vt369(nes) ? nes->cart.header[13] >> 4 : 0;
	return board >= 5 && board <= 8 ? board - 4 : board == 9 ? 3 : board == 10 ? 2 : board == 11 ? 4 : 0;
}

// 10: the protection chip as 6, and a 24C04 EEPROM on $4152 (bit 2 SCL, bit 3 SDA) and $4153 (bit 3).
// 11: the serial ROM as 8, a 24C02 on $410F (bit 5 SCL) and port $4139 (bit 0 SDA)
static bool vt369Eeprom(const struct NES* nes) {
	int board = nes->cart.header[13] >> 4;
	return vt369(nes) && (board == 10 || board == 11);
}

// 12: the LCD as 9, and a chip at $70 on an I2C bus on port $414B (bit 7 SCL, bit 6 SDA), whose registers
// from $C1 on are 60 bytes of code the menu runs
enum { CODE_CHIP = 8 };
static uint8_t codeChip(const struct NES* nes, uint16_t address) {
	return nes->cart.misc && nes->cart.miscSize >= 0x1100 && address >= 0xC1 && address < 0xC1 + 60 ? nes->cart.misc[0x1000 + address - 0xC1] : 0;
}

enum { EE_IDLE, EE_DEVICE, EE_ADDRESS, EE_WRITE, EE_READ, EE_ACK, EE_ACK_IN };

// The 24C04's lines: after a start, the device byte ($A0, bit 1 the address's bit 8, bit 0 read), the
// address and bytes to write (16 to a page), or bytes read from the address on, each acknowledged
static void eepromPins(struct NES* nes, bool scl, bool sda) {
	struct OneBus* s = OB;
	uint8_t* rom = nes->cart.wram + EEPROM;
	bool code = s->bank == CODE_CHIP;
	// The line is low while either end pulls it
	sda = sda && (!code || s->ee.out);
	if (s->ee.scl && scl && s->ee.sda != sda) {
		// A start (data falling with the clock high) or a stop (rising)
		s->ee.mode = sda ? EE_IDLE : EE_DEVICE;
		s->ee.count = 0;
		s->ee.data = 0;
		s->ee.out = true;
	} else if (!s->ee.scl && scl) {
		switch (s->ee.mode) {
		case EE_DEVICE: case EE_ADDRESS: case EE_WRITE:
			s->ee.data = (uint8_t) (s->ee.data << 1 | sda);
			if (++s->ee.count < 8) {
				break;
			}
			if (s->ee.mode == EE_DEVICE && (s->ee.data & 0xFC) != (code ? 0xE0 : 0xA0)) {
				s->ee.mode = EE_IDLE;
				break;
			}
			if (s->ee.mode == EE_DEVICE) {
				s->ee.address = (uint16_t) ((s->ee.address & 0xFF) | (s->ee.data & 2) << 7);
				s->ee.next = s->ee.data & 1 ? EE_READ : EE_ADDRESS;
			} else if (s->ee.mode == EE_ADDRESS) {
				s->ee.address = (uint16_t) ((s->ee.address & 0x100) | s->ee.data);
				s->ee.next = EE_WRITE;
			} else {
				if (!code) {
					rom[s->ee.address] = s->ee.data;
				}
				s->ee.address = (uint16_t) ((s->ee.address & 0x1F0) | ((s->ee.address + 1) & 0xF));
				s->ee.next = EE_WRITE;
			}
			s->ee.mode = EE_ACK;
			break;
		case EE_READ:
			if (++s->ee.count == 8) {
				s->ee.address = (s->ee.address + 1) & 0x1FF;
				s->ee.mode = EE_ACK_IN;
			}
			break;
		case EE_ACK:
			s->ee.mode = s->ee.next;
			s->ee.count = 0;
			s->ee.data = 0;
			break;
		case EE_ACK_IN:
			s->ee.mode = sda ? EE_IDLE : EE_READ;
			s->ee.count = 0;
			break;
		}
	} else if (s->ee.scl && !scl) {
		// What it drives on the data line next: an acknowledge, or the byte's next bit
		s->ee.out = s->ee.mode == EE_ACK ? false :
			s->ee.mode == EE_READ ? (code ? codeChip(nes, s->ee.address) : rom[s->ee.address]) >> (7 - s->ee.count) & 1 : true;
	}
	s->ee.scl = scl;
	s->ee.sda = sda;
}

// 9: the serial ROM as 7, and an ILI9335 LCD controller's 8080 bus on the GPIO pins: $414F bits 0-4 and
// $41E7 bits 2-4 the data, $4147 bit 6 chip select and bit 5 write (both low), $414B bit 1 register
// select (low for the index), $41EB bit 4 read (low)
static bool vt369Lcd(const struct NES* nes) {
	int board = nes->cart.header[13] >> 4;
	return vt369(nes) && (board == 9 || board == 12);
}

// The controller's pins at a write to one: a byte on a rising write strobe, the index's low byte after its
// high one; a rising read strobe moves on to a register's low byte
static void lcdPins(struct OneBus* s, uint16_t address, uint8_t old) {
	uint8_t now = s->r41x[address & 0xFF];
	bool selected = !(s->r41x[0x47] & 0x40);
	if ((address == 0x4147 && (old ^ now) & 0x40) || (address == 0x414B && (old ^ now) & 0x02)) {
		s->lcdLow = false;
	}
	if (address == 0x4147 && selected && !(old & 0x20) && (now & 0x20) && !(s->r41x[0x4B] & 0x02)) {
		s->lcdIndex = (uint16_t) (s->lcdIndex << 8 | (s->r41x[0x4F] & 0x1F) | (s->r41x[0xE7] & 0x1C) << 3);
	}
	if (address == 0x41EB && selected && !(old & 0x10) && (now & 0x10)) {
		s->lcdLow = !s->lcdLow;
	}
}

// What the controller drives on the data lines while selected and read: register 0 is its driver code,
// $9335; it reads 0 from the others; the lines are high otherwise
static uint8_t lcdData(const struct OneBus* s) {
	if ((s->r41x[0x47] & 0x40) || (s->r41x[0xEB] & 0x10)) {
		return 0xFF;
	}
	return s->lcdIndex ? 0 : s->lcdLow ? 0x35 : 0x93;
}

// The LCD board's chip answers command $10 with a byte for the parameter that follows. Only the answers
// to the four parameters its menu sends are known (MAME's, observed); the chip's function isn't
static uint8_t lateAnswer(uint8_t parameter) {
	return parameter == 0x02 ? 0x01 : parameter == 0x6D ? 0x1E : parameter == 0xB2 ? 0x02 : 0x00;
}

// The serial ROM's lines: selected, it takes an 8-bit command, and after $20 or $30 shifts out its 256
// bytes from the first, most significant bit first, a bit a rising clock
static void serialRomPins(struct NES* nes, bool deselect, bool clock, bool data) {
	struct OneBus* s = OB;
	if (deselect != s->chip.select) {
		s->chip.answering = false;
		s->chip.late = 0;
		s->chip.command = 0;
		s->chip.bits = deselect ? 0 : 8;
	}
	if (clock && !s->chip.clock && !deselect) {
		if (s->chip.late == 2) {
			s->chip.out = s->chip.answer >> 7;
			s->chip.answer = (uint8_t) (s->chip.answer << 1);
			s->chip.late = --s->chip.bits ? 2 : 0;
		} else if (s->chip.answering) {
			uint32_t bit = s->chip.command++ & 0x7FF;
			const uint8_t* rom = nes->cart.misc && nes->cart.miscSize >= 0x1100 ? nes->cart.misc + 0x1000 : NULL;
			s->chip.out = rom && rom[bit >> 3] >> (~bit & 7) & 1;
		} else if (s->chip.bits) {
			s->chip.command = (s->chip.command << 1 | data) & 0xFF;
			if (--s->chip.bits == 0 && s->chip.late == 1) {
				s->chip.answer = lateAnswer((uint8_t) s->chip.command);
				s->chip.late = 2;
				s->chip.bits = 8;
			} else if (s->chip.bits == 0) {
				s->chip.answering = s->chip.command == 0x20 || s->chip.command == 0x30;
				s->chip.late = s->chip.command == 0x10 && vt369Lcd(nes);
				s->chip.bits = s->chip.late ? 8 : 0;
				s->chip.command = 0;
			}
		}
	}
	s->chip.select = deselect;
	s->chip.clock = clock;
}

// What a VT369 board's port reads: the chip's line where the direction register makes it an input, the
// last value written elsewhere
static uint8_t portRead(uint8_t in, uint8_t latch, uint8_t direction) {
	return (uint8_t) ((in & ~direction) | (latch & direction));
}

// The protection chip's clock and data lines: it answers a command with its parameter's two's complement,
// nibbles swapped
static void chipPins(struct OneBus* s, bool clock, bool data) {
	if (clock && !s->chip.clock) {
		if (!s->chip.answering) {
			s->chip.command = (s->chip.command << 1 | data) & 0xFFFFF;
			if (++s->chip.bits == 20) {
				uint8_t v = (uint8_t) (0x100 - (s->chip.command >> 2 & 0xFF));
				s->chip.answer = (uint8_t) (v << 4 | v >> 4);
				s->chip.answering = true;
				s->chip.bits = 0;
			}
		} else {
			s->chip.out = s->chip.answer >> 7;
			s->chip.answer = (uint8_t) (s->chip.answer << 1);
			if (++s->chip.bits == 9) {
				s->chip.answering = false;
				s->chip.bits = 0;
			}
		}
	}
	s->chip.clock = clock;
}

// A VT32 with the RAM it needs in the work RAM: 8 KB of CPU RAM and the extended palette
static bool vt32Ram(const struct NES* nes) {
	return vt32(nes) && nes->cart.wramSize >= 0x8000;
}

// The CPU RAM past 2 KB; a VT32 has the NES's 2 KB, mirrored
static bool ram4k(const struct NES* nes) {
	return vt09(nes) && !vt32(nes) && nes->cart.wramSize >= 0x3000;
}

// A VT369 in its new video modes ($201E's low bits; bit 4 alone keeps the NES's)
static bool extended(const struct NES* nes, const struct OneBus* s) {
	return nes->internalRom && (s->r20[0xE] & 0x0F);
}

// $4160-$4161: where a VT369 sees its flash start, in 8 KB
static int relative(const struct OneBus* s) {
	return s->r41x[0x60] | (s->r41x[0x61] & 0x0F) << 8;
}

// The flash's top address lines a VT369's port drives (vt369Bank()), as 1 KB pages
static uint32_t flashHigh(const struct OneBus* s) {
	switch (s->bank) {
	case 1:
		return (s->r41x[0x52] & 1u) << 15;
	case 2:
		return (s->r41x[0x1E] & 1u) << 15;
	case 3:
		return (s->r41x[0xE6] & 3u) << 15;
	case 4:
		return (s->r41x[0x39] & s->r41x[0x38] & 2u) << 13;
	case 5:
		return (s->r41x[0x0F] & 0x20u) << 9;
	default:
		return 0;
	}
}

// The pages below those lines, which the chip's own addresses wrap within: 32 MB, or 16 MB under A24
static uint32_t flashWindow(const struct OneBus* s) {
	return s->bank >= 4 ? 0x3FFF : 0x7FFF;
}

// A 1 KB page of the flash from the SoC's own: a VT369's start ($4160-$4161) moves it on, and $412C's
// lines replace its top bits over a window of 32 MB (one line on A25) or 16 MB
static uint32_t flashPage(const struct OneBus* s, uint32_t page) {
	switch (s->wiring) {
	case 0: case 1:
		page += (uint32_t) relative(s) * 8;
		return s->bank ? (page & flashWindow(s)) | flashHigh(s) : page;
	case 2: case 7:
		return (page & 0x7FFF) | s->outer;
	default:
		return (page & 0x3FFF) | s->outer;
	}
}

static uint32_t patternPage(const struct OneBus* s, uint32_t page) {
	return s->wiring == 7 ? (page & 0x7FFF) | s->outerChr : flashPage(s, page);
}

static int scramble(const struct NES* nes) {
	return nes->cart.submapper <= 5 ? nes->cart.submapper : 0;
}

// $2010-$201F as the register written or read: $2012-$2017 in the chip's order
static int register20(const struct NES* nes, uint16_t address) {
	int r = address & 0xF;
	return r >= 2 && r <= 7 ? 2 + ppuOrder[scramble(nes)][r - 2] : r;
}

// An 8 KB program bank number through $410A and $410B's mixing, and $4100's outer bank
static int prgBank(const struct OneBus* s, uint8_t bank) {
	static const uint8_t low[8] = { 0x3F, 0x1F, 0x0F, 0x07, 0x03, 0x01, 0x00, 0xFF };
	uint8_t m = low[s->r41[0xB] & 7];
	return (int) (flashPage(s, (uint32_t) ((s->r41[0] & 0xF0) << 4 | (s->r41[0xA] & (uint8_t) ~m) | (bank & m)) * 8) / 8);
}

// A 1 KB pattern bank for PPU address a ($0000-$1FFF), or -1 for none
static int chrBank(const struct OneBus* s, uint16_t a) {
	int sel = (a >> 10 & 7) ^ (s->r41[5] & 0x80 ? 4 : 0);
	int bank;
	if (sel < 2) {
		bank = (s->r20[6] & 0xFE) | (a >> 10 & 1);
	} else if (sel < 4) {
		bank = (s->r20[7] & 0xFE) | (a >> 10 & 1);
	} else {
		bank = s->r20[2 + (sel - 4)];
	}
	static const uint8_t high[8] = { 0x00, 0x80, 0xC0, 0, 0xE0, 0xF0, 0xF8, 0 };
	uint8_t mix = s->r20[0xA] & 7;
	if (mix == 3 || mix == 7) {
		return -1;
	}
	return (bank & ~high[mix]) | (s->r20[0xA] & high[mix]);
}

static int chrPage(const struct OneBus* s, uint16_t a) {
	int bank = chrBank(s, a);
	return bank < 0 ? 0 : (int) patternPage(s, (uint32_t) ((s->r41[0] & 0x0F) << 11 | (s->r20[8] >> 4 & 7) << 8 | bank));
}

// 8 KB of CHR RAM in place of the flash: a VT32's, or a board's past the 16 MB its flash takes of the
// chip's addresses
static bool chrRam(const struct NES* nes, const struct OneBus* s) {
	return nes->cart.vram && ((s->bank >= 5 && (s->r41[0] & 8)) || (s->isVt32 && ((s->r411d & 4) || (s->r4242 & 1))));
}

// A pattern byte as a VT32 reads it from the flash with $411E at $C0
static uint8_t swapped(uint8_t b) {
	return (uint8_t) ((b & 0x08) << 4 | (b & 0x20) << 1 | (b & 0x40) >> 1 | (b & 0x01) << 4 | (b & 0x80) >> 4 |
		(b & 0x02) << 1 | (b & 0x04) >> 1 | (b & 0x10) >> 4);
}

// A pattern byte as the VT03 fetches it: in the extended modes the bank's top bits are eva, and a
// 16-colour tile's planes 2 and 3 (upper) follow its planes 0 and 1
static inline __attribute__((always_inline)) uint8_t vtFetch(struct NES* nes, const struct OneBus* s, uint16_t a, bool upper, bool four, bool extended, int eva) {
	if (chrRam(nes, s)) {
		return nes->cart.vram[a & 0x1FFF];
	}
	int bank = chrBank(s, a);
	if (bank < 0) {
		return 0;
	}
	uint32_t at = extended ? (uint32_t) (s->r41[0] & 0x0F) << 21 | (uint32_t) bank << 13 | eva << 10 | (a & 0x3FF)
		: (uint32_t) (s->r41[0] & 0x0F) << 21 | (s->r20[8] >> 4 & 7) << 18 | (uint32_t) bank << 10 | (a & 0x3FF);
	if (four) {
		at = s->r20[0] & 0x40 ? at << 1 | upper : ((at & ~0xFu) << 1) | upper << 4 | (at & 0xF);
	}
	uint32_t page = patternPage(s, at >> 10);
	if (__builtin_expect(nes->cart.wramSize == 0x20000, 0)) {
		const uint8_t* ram = busRamPage(nes, page);
		if (ram) {
			return ram[at & 0x3FF];
		}
	}
	uint8_t value = nes->cart.chr[(page << 10 | (at & 0x3FF)) % nes->cart.chrSize];
	return s->chrSwap ? swapped(value) : value;
}

static inline int bit(uint8_t b, int i) {
	return b >> (7 - i) & 1;
}

enum { PENS_VT03, PENS_VT369, PENS_VT32 };

// The $4FFx chips that swap opcode bits 4-5, 6-7 with 1-2, or 6-7 keep the VT03's 12-bit colours
static bool vt03Colours(const struct NES* nes) {
	int swap = nes->cpu.opcodeSwap & OPCODE_SWAP_KIND;
	return swap == OPCODE_SWAP_4_5 || swap == OPCODE_SWAP_6_7_1_2 || swap == OPCODE_SWAP_6_7;
}

// A VT32's 12-bit RGB (red in the low bits) as 15-bit RGB marked $8000
static inline uint16_t rgb12(int c) {
	return (uint16_t) (0x8000 | (c & 0xF) << 11 | (c >> 4 & 0xF) << 6 | (c >> 8 & 0xF) << 1);
}

// A $3F00 palette write: the PPU's copy mirrors $3F10 onto $3F00, a VT32's 16x16 tiles read the bytes as written
static void paletteWrite(struct NES* nes, struct OneBus* s, int p, uint8_t value) {
	s->palette[p < 0x20 && (p & 0x13) == 0x10 ? p & ~0x10 : p] = value;
	if (vt32Ram(nes)) {
		nes->cart.wram[EXT_PALETTE | 0x100 | p] = value;
	}
}

// A VT32's 16x16 tiles ($201C at $0A, $2E or $6E, or $6D for two layers)
static bool tiles16(const struct OneBus* s) {
	uint8_t m = s->r20[0xC];
	return s->isVt32 && (m == 0x0A || m == 0x2E || m == 0x6E || m == 0x6D);
}

// A pen's colour: 12 bits from the palette's two halves, a VT03's (marked $1000 for the frontend) or a
// VT32's RGB (red in the low bits, made 15-bit RGB marked $8000), a VT369's 15-bit RGB, or an NES colour
static inline __attribute__((always_inline)) uint16_t vtColor(const struct NES* nes, const struct OneBus* s, int pen, int pens) {
	const struct Ppu* ppu = &nes->ppu;
	if (s->r20[0] & 0x80) {
		if (pens == PENS_VT369) {
			return 0x8000 | s->palette[pen] | (s->palette[pen | 0x80] & 0x7F) << 8;
		}
		int c = (s->palette[pen] & 0x3F) | (s->palette[pen | 0x80] & 0x3F) << 6;
		if (pens == PENS_VT32) {
			return rgb12(c);
		}
		return (uint16_t) (0x1000 | c);
	}
	return (s->palette[pen] & (ppu->gray ? 0x30 : 0x3F)) | (ppu->emphRed ? 0x40 : 0) | (ppu->emphGreen ? 0x80 : 0) |
		(ppu->emphBlue ? 0x100 : 0);
}

// Its 32x32 sprites of 4-bit pixels ($201C at $2E, $6E or $6D)
static bool sprites32(const struct OneBus* s) {
	return s->isVt32 && (s->r20[0xC] & 0x24) == 0x24;
}

// The colour of an 8-bit pixel of either: the $3E00 palette's (bit 7 set) or the $3F00 one's
static uint16_t wideColor(const struct NES* nes, uint8_t pixel) {
	const uint8_t* half = &nes->cart.wram[pixel & 0x80 ? EXT_PALETTE : EXT_PALETTE + 0x100];
	return rgb12((half[pixel & 0x7F] & 0x3F) | (half[(pixel & 0x7F) + 0x80] & 0x3F) << 6);
}

// A line of a VT32's 16x16 tiles from the name table at v, plus table, over what is there: two bytes a
// tile (12-bit number) in rows of 16, and from bank and $2018's base 256 bytes of pixels a tile, or
// (four) 128 of 4-bit ones, the low nibble first, with the second byte's top bits as their top four
static void tiles16Layer(const struct NES* nes, const struct OneBus* s, uint16_t v, int fineX, int table, uint8_t bank, bool four,
		uint16_t* color, uint8_t* opaque) {
	uint16_t row = (uint16_t) (0x2000 | table | (v & 0xC00) >> 1 | (v & 0x3C0) >> 1);
	int col = (v & 0x1F) >> 1, x = -((v & 1) << 3 | fineX), fineY = (v >> 12 & 7) | (v & 0x20) >> 2;
	uint32_t base = (uint32_t) (s->r41[0] & 0x0F) << 22 | (uint32_t) bank << 11 | (uint32_t) s->r20[8] << 15;
	for (int t = 0; t < 17; t++, x += 16) {
		uint16_t e = (uint16_t) (row + col * 2);
		uint8_t high = nes->chrPages[(e + 1) >> 10][(e + 1) & 0x3FF];
		int tile = nes->chrPages[e >> 10][e & 0x3FF] | (high & 0x0F) << 8;
		uint32_t at = base + (uint32_t) (four ? tile * 128 + fineY * 8 : tile * 256 + fineY * 16);
		const uint8_t* p = &nes->cart.chr[((patternPage(s, at >> 10) << 10) | (at & 0x3FF)) % nes->cart.chrSize];
		for (int i = 0; i < 16; i++) {
			int pixel = four ? p[i >> 1] >> (i & 1) * 4 & 15 : p[i];
			if (x + i < 0 || x + i > 255 || (!pixel && opaque[x + i])) {
				continue;
			}
			color[x + i] = wideColor(nes, (uint8_t) (four ? pixel | (high & 0xF0) : pixel));
			opaque[x + i] = pixel != 0;
		}
		if (++col > 15) {
			col = 0;
			row ^= 0x200;
		}
	}
}

// The background with $201C at $6D: 16-colour tiles from $2017 over a second layer of them, which has the
// name table at $2400, $2016's bank and no scroll; else 256-colour ones from $2017 alone
static void tiles16Line(const struct NES* nes, const struct OneBus* s, int line, uint16_t* color, uint8_t* opaque) {
	bool two = s->r20[0xC] == 0x6D;
	if (two) {
		tiles16Layer(nes, s, (uint16_t) ((line & 7) << 12 | (line >> 3) << 5), 0, 0x400, s->r20[6], true, color, opaque);
	}
	tiles16Layer(nes, s, s->lineV, s->lineX, 0, s->r20[7], two, color, opaque);
}

// Its 32x32 sprites over a finished line: 512 bytes a tile, the low nibble first, 64 tiles from each of
// $2012-$2015 (2 KB steps), and attribute bits 0-3 the pixel's top four
static void sprites32Line(const struct NES* nes, const struct OneBus* s, int line, uint16_t* out, const uint8_t* opaque) {
	const struct Ppu* ppu = &nes->ppu;
	bool taken[256] = { false };
	for (int i = 0; i < 64; i++) {
		const uint8_t* o = &ppu->oam[i * 4];
		int row = line - (o[0] + 1);
		if (row < 0 || row > 31) {
			continue;
		}
		row = o[2] & 0x80 ? 31 - row : row;
		uint32_t at = (uint32_t) (s->r41[0] & 0x0F) << 22 | (uint32_t) s->r20[8] << 15;
		at += ((uint32_t) s->r20[2 + (o[1] >> 6)] << 11) + (uint32_t) (o[1] & 0x3F) * 512 + (uint32_t) row * 16;
		const uint8_t* p = &nes->cart.chr[((patternPage(s, at >> 10) << 10) | (at & 0x3FF)) % nes->cart.chrSize];
		for (int px = 0; px < 32 && o[3] + px < 256; px++) {
			int x = o[3] + px, q = o[2] & 0x40 ? 31 - px : px;
			int pix = p[q >> 1] >> (q & 1) * 4 & 15;
			if (!pix || taken[x] || (x < 8 && !ppu->showSpritesLeft)) {
				continue;
			}
			taken[x] = true;
			if (!(o[2] & 0x20) || !opaque[x]) {
				out[x] = wideColor(nes, (uint8_t) ((o[2] & 0x0F) << 4 | pix));
			}
		}
	}
}

// Each bit of a pattern byte as a byte of its own, the leftmost pixel lowest: eight pixels at once
static uint64_t spread[256];

static void buildSpread(void) {
	if (spread[1]) {
		return;
	}
	for (int b = 0; b < 256; b++) {
		for (int i = 0; i < 8; i++) {
			spread[b] |= (uint64_t) (b >> (7 - i) & 1) << (i * 8);
		}
	}
}

typedef uint8_t Bytes16 __attribute__((vector_size(16)));

// The attribute of the tile at v, and with it the low bits of its bank in extended mode
static inline int tileAttribute(const struct NES* nes, uint16_t v) {
	uint16_t ad = 0x23C0 | (v & 0x0C00) | (v >> 4 & 0x38) | (v >> 2 & 7);
	return nes->chrPages[ad >> 10][ad & 0x3FF] >> ((v >> 4 & 4) | (v & 2)) & 3;
}

static inline int tileEva(const struct OneBus* s, int attribute) {
	return attribute | ((s->r20[1] & 2) ? (s->r41[6] & 1) << 2 : (s->r20[8] & 8) >> 1);
}

// A whole line again, from where it started: 16-colour tiles and sprites, 16-pixel-wide sprites, the
// extended modes' banks and the 12-bit colours
static void vtLine(struct NES* nes, const struct OneBus* s, int line) {
	const struct Ppu* ppu = &nes->ppu;
	uint8_t mode = s->r20[0];
	bool bgFour = mode & 2, spFour = mode & 4, bgExt = mode & 0x10, spExt = mode & 8, wide = (mode & 5) == 5;
	// The tiles' pixels with a tile's room either side: the scroll starts a tile early, the last runs past
	uint8_t bgLine[8 + 256 + 8] __attribute__((aligned(16))) = { 0 };
	uint8_t* bg = bgLine + 8;
	uint8_t sp[256] __attribute__((aligned(16))) = { 0 }, behind[256] __attribute__((aligned(16))) = { 0 };
	uint16_t direct[256];
	bool big = ppu->showBg && tiles16(s);
	if (big) {
		tiles16Line(nes, s, line, direct, bg);
	} else if (ppu->showBg) {
		uint16_t v = s->lineV;
		int fineY = v >> 12 & 7;
		for (int t = 0; t < 33; t++) {
			uint16_t nt = 0x2000 | (v & 0xFFF);
			uint8_t tile = nes->chrPages[nt >> 10][nt & 0x3FF];
			int attr = tileAttribute(nes, v), eva = tileEva(s, attr);
			uint16_t a = (ppu->bgTable ? 0x1000 : 0) | tile << 4 | fineY;
			uint8_t p0 = vtFetch(nes, s, a, false, bgFour, bgExt, eva), p1 = vtFetch(nes, s, a + 8, false, bgFour, bgExt, eva);
			uint8_t p2 = bgFour ? vtFetch(nes, s, a, true, true, bgExt, eva) : 0;
			uint8_t p3 = bgFour ? vtFetch(nes, s, a + 8, true, true, bgExt, eva) : 0;
			uint64_t pix = spread[p0] | spread[p1] << 1 | spread[p2] << 5 | spread[p3] << 6;
			if (!(bgFour && bgExt)) {
				// The palette on the opaque pixels alone
				pix += ((pix | pix >> 1 | pix >> 5 | pix >> 6) & 0x0101010101010101ull) * (uint64_t) (4 * attr);
			}
			memcpy(bg + t * 8 - s->lineX, &pix, 8);
			if ((v & 0x1F) == 0x1F) {
				v = (v & ~0x1F) ^ 0x400;
			} else {
				v++;
			}
		}
		if (!ppu->showBgLeft) {
			memset(bg, 0, 8);
		}
	}
	if (ppu->showSprites && !sprites32(s)) {
		int height = ppu->tall ? 16 : 8, width = wide ? 16 : 8, count = 0;
		for (int i = 0; i < 64; i++) {
			const uint8_t* o = &ppu->oam[i * 4];
			int row = line - (o[0] + 1);
			if (row < 0 || row >= height) {
				continue;
			}
			if (++count > 8 && !nes->noSpriteLimit) {
				break;
			}
			if (o[2] & 0x80) {
				row = height - 1 - row;
			}
			uint16_t a = height == 16 ? (o[1] & 1) << 12 | (o[1] & 0xFE) << 4 | (row & 8) << 1 | (row & 7)
				: (ppu->spriteTable ? 0x1000 : 0) | o[1] << 4 | row;
			int eva = o[2] >> 2 & 7;
			uint8_t p0 = vtFetch(nes, s, a, false, spFour, spExt, eva), p1 = vtFetch(nes, s, a + 8, false, spFour, spExt, eva);
			uint8_t p2 = spFour ? vtFetch(nes, s, a, true, true, spExt, eva) : 0;
			uint8_t p3 = spFour ? vtFetch(nes, s, a + 8, true, true, spExt, eva) : 0;
			for (int px = 0; px < width; px++) {
				int x = o[3] + px;
				if (x > 255 || (x < 8 && !ppu->showSpritesLeft) || sp[x]) {
					continue;
				}
				int q = o[2] & 0x40 ? width - 1 - px : px, pix;
				if (wide) {
					pix = q < 8 ? bit(p0, q) | bit(p1, q) << 1 : bit(p2, q - 8) | bit(p3, q - 8) << 1;
				} else {
					pix = bit(p0, q) | bit(p1, q) << 1 | bit(p2, q) << 5 | bit(p3, q) << 6;
				}
				if (pix) {
					sp[x] = (uint8_t) (0x10 + 4 * (o[2] & 3) + pix);
					behind[x] = o[2] & 0x20;
				}
			}
		}
	}
	uint16_t* out = &nes->frameBuffer[line * NES_WIDTH];
	int pens = vt369(nes) && !vt03Colours(nes) ? PENS_VT369 : vt32(nes) ? PENS_VT32 : PENS_VT03;
	// Every pen a line can use is below 128: a tile's at most $6F, a sprite's $7F
	uint16_t colors[128];
	for (int pen = 0; pen < 128; pen++) {
		colors[pen] = vtColor(nes, s, pen, pens);
	}
	// Sixteen pixels at a time: a sprite's pen where it's opaque and the tile's isn't, or it's in front
	uint8_t pen[256] __attribute__((aligned(16))), spriteShown[256] __attribute__((aligned(16)));
	for (int x = 0; x < 256; x += 16) {
		Bytes16 b, p, h;
		memcpy(&b, bg + x, 16);
		memcpy(&p, sp + x, 16);
		memcpy(&h, behind + x, 16);
		Bytes16 shown = (Bytes16) ((p != 0) & ((b == 0) | (h == 0)));
		Bytes16 chosen = (p & shown) | (b & ~shown);
		memcpy(pen + x, &chosen, 16);
		memcpy(spriteShown + x, &shown, 16);
	}
	if (big) {
		for (int x = 0; x < 256; x++) {
			out[x] = spriteShown[x] ? colors[pen[x] & 0x7F] : direct[x];
		}
	} else {
		for (int x = 0; x < 256; x++) {
			out[x] = colors[pen[x] & 0x7F];
		}
	}
	if (ppu->showSprites && sprites32(s)) {
		sprites32Line(nes, s, line, out, bg);
	}
}

// A byte of the flash as a VT369's new modes read it, from a base in 8 KB ($2020-$2023)
static uint8_t vt369Fetch(const struct NES* nes, const struct OneBus* s, int base, uint32_t at) {
	uint32_t a = ((uint32_t) (base + relative(s)) << 13) + at;
	a = s->bank ? (a & (flashWindow(s) << 10 | 0x3FF)) | flashHigh(s) << 10 : a;
	return nes->cart.chr[a % nes->cart.chrSize];
}

// n bytes of the flash from at, as vt369Fetch reads them one by one: at once while they share a 1 KB
// page and don't wrap the chip
static void vt369Bytes(const struct NES* nes, const struct OneBus* s, int base, uint32_t at, uint8_t* out, int n) {
	uint32_t a = ((uint32_t) (base + relative(s)) << 13) + at;
	if ((a & 0x3FF) + (uint32_t) n <= 0x400) {
		a = s->bank ? (a & (flashWindow(s) << 10 | 0x3FF)) | flashHigh(s) << 10 : a;
		uint32_t i = a % nes->cart.chrSize;
		if (i + (uint32_t) n <= nes->cart.chrSize) {
			memcpy(out, &nes->cart.chr[i], (size_t) n);
			return;
		}
	}
	for (int k = 0; k < n; k++) {
		out[k] = vt369Fetch(nes, s, base, at + (uint32_t) k);
	}
}

// An extended palette entry: 15-bit RGB, blue in the low bits
static uint16_t vt369Color(const uint8_t* palette, int pen) {
	return 0x8000 | ((palette[pen * 2] | palette[pen * 2 + 1] << 8) & 0x7FFF);
}

// A VT369 line in the new modes as MAME draws them: packed 16- and 256-colour tiles whose attribute
// picks the bank, high resolution's every other pixel, up to 128 sprites from 512 bytes of OAM, and the
// extended palette's colours ($3C00 tiles, $3E00 sprites)
static void vt369Line(struct NES* nes, const struct OneBus* s, int line) {
	const struct Ppu* ppu = &nes->ppu;
	const uint8_t* palette = &nes->cart.wram[EXT_PALETTE];
	uint8_t c = s->r20[0xC], d = s->r20[0xD], e = s->r20[0xE];
	bool high = c & 4, eight = (c & 3) == 2;
	int bgBase = s->r202x[0] | s->r202x[1] << 8, spBase = s->r202x[2] | s->r202x[3] << 8;
	uint16_t* out = &nes->frameBuffer[line * NES_WIDTH];
	// Bit 1 a tile's pixel, bit 0 a sprite's
	uint8_t taken[256] = { 0 };
	for (int x = 0; x < 256; x++) {
		out[x] = vt369Color(palette, 0);
	}
	// Names of two bytes a tile, 64 bytes a row in one 2 KB table (the vertical table 30 rows on), no
	// attributes, the pattern table bit 256 tiles further, 4096 tiles in all
	bool wideNames = c == 0x12 && d == 0x09 && e == 0x0F && (s->r202x[0] & 0x10) && s->r202x[2] == 0x08;
	if (ppu->showBg) {
		uint16_t v = s->lineV;
		int fineY = v >> 12 & 7;
		// The tiles' pixels with a tile's room either side, as in vtLine()
		uint8_t tilesLine[8 + 256 + 8] = { 0 };
		uint8_t* tiles = tilesLine + 8;
		for (int t = 0; t < 33; t++) {
			uint32_t tile;
			int attr = 0;
			if (wideNames) {
				uint16_t nt = (uint16_t) (0x2000 | (((v >> 5 & 0x1F) + (v & 0x800 ? 30 : 0)) & 0x1F) << 6 | (v & 0x1F) << 1);
				tile = nes->chrPages[nt >> 10][nt & 0x3FF] | nes->chrPages[nt >> 10][(nt + 1) & 0x3FF] << 8;
				tile = (tile + (ppu->bgTable ? 0x100 : 0)) & 0xFFF;
			} else {
				uint16_t nt = 0x2000 | (v & 0xFFF);
				tile = nes->chrPages[nt >> 10][nt & 0x3FF];
				uint16_t ad = 0x23C0 | (v & 0x0C00) | (v >> 4 & 0x38) | (v >> 2 & 7);
				attr = nes->chrPages[ad >> 10][ad & 0x3FF] >> ((v >> 4 & 4) | (v & 2)) & 3;
			}
			uint8_t pix[8], b[16];
			if (high) {
				vt369Bytes(nes, s, bgBase, (uint32_t) attr << 16 | tile << 8 | fineY << 5, b, 16);
				for (int i = 0; i < 8; i++) {
					pix[i] = b[i * 2];
				}
			} else if (eight) {
				vt369Bytes(nes, s, bgBase, (uint32_t) attr << 14 | tile << 6 | fineY << 3, pix, 8);
			} else {
				vt369Bytes(nes, s, bgBase, (uint32_t) attr << 13 | tile << 5 | fineY << 2, b, 4);
				for (int i = 0; i < 8; i++) {
					pix[i] = b[i >> 1] >> (i & 1) * 4 & 15;
				}
			}
			memcpy(tiles + t * 8 - s->lineX, pix, 8);
			if ((v & 0x1F) == 0x1F) {
				v = (v & ~0x1F) ^ (wideNames ? 0 : 0x400);
			} else {
				v++;
			}
		}
		for (int x = ppu->showBgLeft ? 0 : 8; x < 256; x++) {
			if (tiles[x]) {
				out[x] = vt369Color(palette, tiles[x]);
				taken[x] = 2;
			}
		}
	}
	if (!ppu->showSprites) {
		return;
	}
	uint8_t oam[512];
	memcpy(oam, ppu->oam, 256);
	memcpy(oam + 256, &nes->cart.wram[EXT_OAM], 256);
	palette += 0x200;
	if (high) {
		// 64 sprites of 8 bytes, 4 to 32 pixels each way, drawn over everything
		for (int i = 0; i < 64; i++) {
			const uint8_t* o = &oam[i * 8];
			int width = 4 << (o[3] >> 4 & 3), height = 4 << (o[3] >> 2 & 3), row = line - o[0];
			bool bytes = o[3] & 0x80;
			if (row < 0 || row >= height) {
				continue;
			}
			uint32_t at = (uint32_t) (o[1] | o[2] << 8) * (bytes ? 4 : 2) * height * width + row * (bytes ? 4 : 2) * width;
			int shown = width < 256 - o[7] ? width : 256 - o[7];
			uint8_t row8[64];
			vt369Bytes(nes, s, spBase, at, row8, bytes ? shown * 2 : shown);
			for (int px = 0; px < shown; px++) {
				int pix = bytes ? row8[px * 2] : row8[px] & 15;
				if (pix) {
					out[o[7] + px] = vt369Color(palette, bytes ? pix : (pix | o[6] << 4) & 0xFF);
				}
			}
		}
		return;
	}
	// 128 sprites: four bytes each, or with $201E bit 2 four tables of 128 (Y, tile, attributes, X)
	bool tables = e & 4;
	for (int i = 0; i < 128; i++) {
		int y = tables ? oam[i] : oam[i * 4], tile = tables ? oam[0x80 + i] : oam[i * 4 + 1];
		int attr = tables ? oam[0x100 + i] : oam[i * 4 + 2], x = tables ? oam[0x180 + i] : oam[i * 4 + 3];
		int pal = attr & 3;
		bool behind = false;
		tile |= (attr & 0x1C) << 6;
		if (d & 8) {
			pal |= (attr & 0x20) >> 3;
			x -= attr & 0x40 ? 256 : 0;
			y -= attr & 0x80 ? 256 : 0;
		} else {
			behind = attr & 0x20;
		}
		int width = 8, height = ppu->tall ? 16 : 8;
		bool four = false, narrow = false;
		if (tables) {
			height = 16;
			if (d & 2) {
				width = 16;
				four = true;
			}
			if (!(d & 4) && (c & 0x10)) {
				narrow = four = true;
			}
		} else if (c == 0x12 && d == 0x0F && e == 0x0B) {
			width = height = 16;
			four = true;
		}
		int row = line - y;
		if (row < 0 || row >= height) {
			continue;
		}
		uint32_t at = narrow ? tile * 32 + row * 4 : (four ? tile * 128 : tile * 64) + row * 8;
		uint8_t b[8];
		vt369Bytes(nes, s, spBase, at, b, 8);
		for (int px = 0; px < width; px++) {
			int xx = x + px, pix = four ? b[px >> 1] >> (px & 1) * 4 & 15 : b[px];
			if (xx < 0 || xx > 255 || !pix || (taken[xx] & (behind ? 3 : 1))) {
				continue;
			}
			out[xx] = vt369Color(palette, four ? pix | pal << 4 : pix);
			taken[xx] |= 1;
		}
	}
}

// The MMC1 mode: 16 KB at $8000 with $C000 fixed to the last, at $C000 with $8000 to the first,
// or 32 KB
static void mmc1Prg(struct NES* nes, const struct OneBus* s) {
	int c = s->mmc1Control, p = s->mmc1Prg;
	for (int i = 0; i < 4; i++) {
		int bank = !(c & 8) ? (p & 0x0E) << 1 | i : c & 4 ? (i < 2 ? p << 1 | i : 0xFC | i) : (i < 2 ? i : p << 1 | (i & 1));
		prg8(nes, (uint16_t) (0x8000 + i * 0x2000), prgBank(s, (uint8_t) bank));
	}
}

// An 8 KB program bank, or the bus RAM's where it is: written with $410B bit 3 set, which sends
// $8000-$FFFF writes to the bus instead of the MMC3 registers
static void busPrg8(struct NES* nes, uint16_t address, int bank) {
	if (busRamPage(nes, (uint32_t) bank * 8)) {
		nesMapWram(nes, address, 0x2000, 8 + (bank & 7), OB->r41[0xB] & 8);
	} else {
		prg8(nes, address, bank);
	}
}

// Which cartridge mapper $8000-$FFFF writes act as: a VT32's $411D bits 0-1, 1 MMC1, 2 UNROM or 3 CNROM,
// or $410B bits 4-5, 3 UNROM or on a VT369 2 MMC1; 0 MMC3
static int mapperMode(const struct NES* nes) {
	const struct OneBus* s = OB;
	int bits = s->r41[0xB] >> 4 & 3;
	if (vt32(nes) && (s->r411d & 3)) {
		return s->r411d & 3;
	}
	return bits == 3 && vt09(nes) ? 2 : bits == 2 && vt369(nes) ? 1 : 0;
}

static void onebusSync(struct NES* nes) {
	struct OneBus* s = OB;
	bool two = s->r41[0xB] & 0x40, swap = s->r41[5] & 0x40;
	if (mapperMode(nes) == 1) {
		mmc1Prg(nes, s);
	} else {
		busPrg8(nes, 0x8000, prgBank(s, two || !swap ? (swap ? s->r41[9] : s->r41[7]) : 0xFE));
		busPrg8(nes, 0xA000, prgBank(s, s->r41[8]));
		busPrg8(nes, 0xC000, prgBank(s, two || swap ? (swap ? s->r41[7] : s->r41[9]) : 0xFE));
		busPrg8(nes, 0xE000, prgBank(s, 0xFF));
	}
	// A VT369's $411C bit 6 puts a program bank at $6000, chosen by $4112
	if (vt369(nes)) {
		if (s->r41x[0x1C] & 0x40) {
			prg8(nes, 0x6000, prgBank(s, s->r41x[0x12]));
		} else {
			wram8(nes);
		}
	}
	if (chrRam(nes, s)) {
		nesMapVram(nes, 0, 0x2000, 0);
	} else {
		// A VT03 board's 8 KB of RAM on the bus at 20 MB (CHR RAM in the header)
		for (int i = 0; i < 8; i++) {
			int page = chrPage(s, (uint16_t) (i << 10));
			uint8_t* ram = busRamPage(nes, (uint32_t) page);
			if (ram) {
				nes->chrPages[i] = ram;
				nes->chrWritable[i] = true;
			} else if (!vt09(nes) && nes->cart.vram && (page & 0x7FF8) == 0x5000) {
				nesMapVram(nes, (uint16_t) (i << 10), 0x400, page & 7);
			} else {
				chr1(nes, (uint16_t) (i << 10), page);
			}
		}
	}
	if (s->r41[6] & 2) {
		int p = s->r41[6] & 1;
		mirrorPages(nes, p, p, p, p);
		for (int i = 8; i < 16; i++) {
			nes->chrWritable[i] = false;
		}
	} else if (s->r41[6] & 1) {
		mirrorPages(nes, 0, 0, 1, 1);
	} else {
		mirrorPages(nes, 0, 1, 0, 1);
	}
}

// One-page mode is for reads: name table writes still follow $4106 bit 0's mirroring, except in the
// MMC1 mode, whose one-page mirroring is the MMC1's
static void nametableWrite(struct NES* nes, uint16_t v, uint8_t value) {
	struct OneBus* s = OB;
	int page = s->r41[6] & 1 ? v >> 11 & 1 : v >> 10 & 1;
	if ((s->r41[6] & 2) && mapperMode(nes) == 1) {
		page = s->r41[6] & 1;
	}
	nes->ppu.ntRam[page << 10 | (v & 0x3FF)] = value;
}

static void timerWrite(struct NES* nes, int reg, uint8_t value) {
	struct OneBus* s = OB;
	s->r41[reg] = value;
	s->running = s->running != 0;
	switch (reg) {
	case 2:
		s->timer = s->r41[1];
		s->running = 1;
		break;
	case 3:
		s->irqOn = false;
		nesSetIrq(nes, IRQ_MAPPER, false);
		break;
	case 4:
		s->irqOn = true;
		break;
	}
}

// $411C on the chips with $4FFx registers that swap other opcode bits: $05 switches the swap off, $07 or
// $87 swaps bits 4-5 and $C5 bits 6-7 and 1-2 (a chip that starts with 4-5 takes both, the others their
// own); it doesn't set the fast mode or $6000 bank
static void vt4ffxSwap(struct NES* nes, int swap, uint8_t value) {
	if (value == 0x05) {
		nes->cpu.opcodeSwap |= OPCODE_SWAP_OFF;
	} else if (value == 0xC5 && (swap == OPCODE_SWAP_6_7_1_2 || swap == OPCODE_SWAP_4_5)) {
		nes->cpu.opcodeSwap = (uint8_t) (swap | (swap == OPCODE_SWAP_4_5 ? OPCODE_SWAP_OTHER : 0));
	} else if ((value == 0x07 || value == 0x87) && (swap == OPCODE_SWAP_4_5 || swap == OPCODE_SWAP_4_5_1_2)) {
		nes->cpu.opcodeSwap = (uint8_t) swap;
	}
}

// $4201: 512 bytes from the page on into both halves of the OAM, which is how high resolution sprites load
static void vt369SpriteDma(struct NES* nes, uint8_t page) {
	nesPpuSync(nes);
	for (int i = 0; i < 512; i++) {
		nes->cpu.addressBus = (uint16_t) ((page << 8) + i);
		uint8_t value = busRead(nes, nes->cpu.addressBus);
		if (i < 256) {
			nes->ppu.oam[i] = value;
		} else {
			nes->cart.wram[EXT_OAM | (i & 0xFF)] = value;
		}
	}
}

// A VT369's registers past the VT03's
static void vt369Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	if (address == 0x4024) {
		s->dmaLow = value;
	} else if (address == 0x4201) {
		vt369SpriteDma(nes, value);
	} else if (address >= 0x4800 && address <= 0x4FFF) {
		nesBoardSync(nes);
		vtSoundWake(&s->sound);
		nes->cart.wram[0x2800 | (address & 0x7FF)] = value;
	} else if (address >= 0x410C && address <= 0x41FF) {
		// The sound CPU's flash follows $4160-$4161 and the top lines, so it catches up before they change
		if (address == 0x4160 || address == 0x4161 || address == 0x4162 || (address == 0x4152 && s->bank == 1) || (address == 0x411E && s->bank == 2) ||
			(address == 0x41E6 && s->bank == 3) || ((address == 0x4138 || address == 0x4139) && s->bank == 4) ||
			(address == 0x410F && s->bank == 5)) {
			nesBoardSync(nes);
		}
		if (address == 0x4162) {
			vtSoundControl(&s->sound, nes, value);
		}
		int swap = nes->cpu.opcodeSwap & OPCODE_SWAP_KIND;
		if (address == 0x411C && swap >= OPCODE_SWAP_4_5) {
			vt4ffxSwap(nes, swap, value);
			return;
		}
		if (address == 0x411C) {
			nesSetCpuFast(nes, value & 0x80);
		}
		uint8_t old = s->r41x[address & 0xFF];
		s->r41x[address & 0xFF] = value;
		if (vt369Lcd(nes) && (address == 0x4147 || address == 0x414B || address == 0x41EB)) {
			lcdPins(s, address, old);
		}
		if (s->bank == CODE_CHIP && (address == 0x4148 || address == 0x414B)) {
			eepromPins(nes, s->r41x[0x4B] & 0x80, !(s->r41x[0x48] & 0x40) || (s->r41x[0x4B] & 0x40));
		}
		if (address == 0x4152 && s->bank != 7 && vt369Eeprom(nes)) {
			eepromPins(nes, value & 4, value & 8);
		} else if (s->bank == 7 && (address == 0x410F || address == 0x4138 || address == 0x4139)) {
			eepromPins(nes, s->r41x[0x0F] & 0x20, !(s->r41x[0x38] & 1) || (s->r41x[0x39] & 1));
		}
		if (address == 0x4152 && s->protection == 1) {
			chipPins(s, value & 1, value & 2);
		} else if (address == 0x414A && s->protection == 2) {
			uint8_t out = value & s->r41x[0x48];
			chipPins(s, out & 0x20, out & 0x10);
		} else if (address == 0x4152 && s->protection == 3) {
			serialRomPins(nes, value & 0x10, value & 0x08, value & 0x20);
		} else if (address == 0x4139 && s->protection == 4) {
			uint8_t out = value & s->r41x[0x38];
			serialRomPins(nes, out & 0x04, !(out & 0x02), out & 0x08);
		}
		// $4138-$4139 are a port on the boards that use them, not the multiplier's mirror
		bool port = s->bank == 4 || s->protection == 4;
		int alu = address >= 0x4130 && address <= 0x4137 ? address - 0x4130 :
			address >= 0x4138 && address <= 0x413D && !(port && address <= 0x4139) ? address - 0x4138 : -1;
		if (alu >= 0) {
			uint8_t* a = s->alu;
			a[alu] = value;
			if (alu == 5) {
				uint32_t product = (uint32_t) (a[0] | a[1] << 8) * (uint32_t) (a[4] | a[5] << 8);
				for (int i = 0; i < 4; i++) {
					a[i] = (uint8_t) (product >> 8 * i);
				}
			} else if (alu == 7 && (a[6] | a[7])) {
				uint32_t n = (uint32_t) a[0] | a[1] << 8 | a[2] << 16 | (uint32_t) a[3] << 24, d = a[6] | a[7] << 8;
				uint32_t quotient = n / d, remainder = n % d;
				for (int i = 0; i < 4; i++) {
					a[i] = (uint8_t) (quotient >> 8 * i);
				}
				a[4] = (uint8_t) remainder;
				a[5] = (uint8_t) (remainder >> 8);
			}
		}
		// $4169 switches a scrambling chip's opcode swap off (1) and on (0)
		if (address == 0x4169 && (swap == OPCODE_SWAP_5_6 || swap == OPCODE_SWAP_1_4) && value <= 1) {
			nes->cpu.opcodeSwap = (uint8_t) ((nes->cpu.opcodeSwap & ~OPCODE_SWAP_OFF) | (value ? OPCODE_SWAP_OFF : 0));
		}
		if (address == 0x4112 || address == 0x411C || address == 0x4160 || address == 0x4161 || address == 0x4152 ||
			address == 0x411E || address == 0x41E6 || address == 0x4138 || address == 0x4139 ||
			(address == 0x410F && s->bank == 5)) {
			onebusSync(nes);
		}
	}
}

// A VT32's registers past the VT09's: its mapper modes and CHR RAM, the opcode key, two latches
static void vt32Write(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	switch (address) {
	case 0x411D:
		s->r411d = value;
		onebusSync(nes);
		break;
	case 0x411E:
		// $05 and $07 give the next jump a key, $00 none; $C0 none, with the pattern data's bits swapped
		s->chrSwap = value == 0xC0;
		nes->ppuReadHook = s->chrSwap;
		if (value == 0x05 || value == 0x07) {
			nes->nextKey = value == 0x05 ? 0xA1 : 0x7E;
		} else if (value == 0x00 || value == 0xC0) {
			nes->nextKey = 0;
		}
		break;
	case 0x4132:
		s->r4132 = value;
		break;
	case 0x4134:
		s->r4134 = value;
		break;
	case 0x4242:
		s->r4242 = value;
		onebusSync(nes);
		break;
	}
}

// $412C's lines on the flash's top address bits: A24 a bank of 16 MB, A25 of 32 MB
static void bankLines(struct NES* nes, uint8_t value) {
	struct OneBus* s = OB;
	uint16_t const a24 = 0x4000, a25 = 0x8000;
	switch (lines(nes)) {
	case 2:
		s->outer = value & 1 ? a25 : 0;
		break;
	case 3:
		s->outer = value & 4 ? a24 : 0;
		break;
	case 4:
		s->outer = value & 2 ? a24 : 0;
		break;
	case 5:
		s->outer = (value & 1 ? a25 : 0) | (value & 2 ? a24 : 0);
		break;
	case 7:
		s->outer = value & 1 ? a25 : 0;
		s->outerChr = value & 2 ? a25 : 0;
		break;
	}
	onebusSync(nes);
}

// The MMC1 mode's register, written with its shift register full
static void mmc1Write(struct OneBus* s, uint16_t address) {
	uint8_t v = s->mmc1Shift;
	switch (address & 0x6000) {
	case 0x0000:
		s->r41[6] = (v & 3) ^ 2;
		s->mmc1Control = v;
		break;
	case 0x2000:
		if (!(s->mmc1Control & 0x10)) {
			v &= 0x1E;
		}
		s->r20[6] = (uint8_t) (v << 2);
		s->r20[7] = (uint8_t) ((v << 2) + 2);
		if (s->mmc1Control & 0x10) {
			break;
		}
		v |= 1;
		// fall through
	case 0x4000:
		for (int i = 0; i < 4; i++) {
			s->r20[2 + i] = (uint8_t) ((v << 2) + i);
		}
		break;
	case 0x6000:
		s->mmc1Prg = v;
		break;
	}
}

// $8000-$FFFF in the MMC1, UNROM and CNROM modes (mapperMode()), onto the SoC's banks
static void cartMapper(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	switch (mapperMode(nes)) {
	case 1:
		if (value & 0x80) {
			s->mmc1Shift = 0x10;
			s->mmc1Control |= 0x0C;
		} else {
			bool full = s->mmc1Shift & 1;
			s->mmc1Shift = (uint8_t) (s->mmc1Shift >> 1 | (value & 1) << 4);
			if (full) {
				mmc1Write(s, address);
				s->mmc1Shift = 0x10;
			}
		}
		break;
	case 2:
		s->r41[7] = (uint8_t) ((value & 0x0F) << 1);
		s->r41[8] = (uint8_t) (s->r41[7] + 1);
		break;
	case 3: {
		uint8_t b = (uint8_t) (value * 8);
		s->r20[6] = b;
		s->r20[7] = (uint8_t) (b + 2);
		for (int i = 0; i < 4; i++) {
			s->r20[2 + i] = (uint8_t) (b + 4 + i);
		}
		break;
	}
	}
	onebusSync(nes);
}

// A drawing pad's voltage on an ADC channel, by how $410F's bits 0-3 drive its two layers: 0111 checks
// for a touch (low while pressed), 0110 puts X on channel 0 and 1001 Y on channel 1. The pad spans the
// picture.
static uint8_t drawingPad(struct NES* nes, int channel) {
	const struct InputConfig* in = &nes->input;
	bool down = in->zapperTrigger && in->zapperX >= 0 && in->zapperY >= 0;
	// The pad's area as the game draws it: x 4-241 and y 41-187 on screen
	int x = (in->zapperX - 4) * 276 / 256, y = (in->zapperY - 41) * 447 / 256;
	x = x < 0 ? 0 : x > 255 ? 255 : x;
	y = y < 0 ? 0 : y > 255 ? 255 : y;
	switch (OB->extraOut[1] & 0x0F) {
	case 0x07:
		return channel == 0 && down ? 0x00 : 0xFF;
	case 0x06:
		return channel == 0 ? (uint8_t) x : 0xFF;
	case 0x09:
		return channel == 1 ? (uint8_t) y : 0xFF;
	}
	return 0xFF;
}

// The pad's ADC0832 on $410F bit 5 (chip select, low), bit 4 (clock) and bit 6 (data in): a start bit
// and two (single-ended, channel) clocked in on rising edges, then one clock, then the conversion out on
// falling edges, MSB first and again LSB first. Its data out is on the built-in pad's Up line.
static void drawingAdc(struct NES* nes, uint8_t lines) {
	struct OneBus* s = OB;
	bool clock = lines & 0x10;
	if (lines & 0x20) {
		s->adc.count = 0;
		s->adc.out = true;
	} else if (clock && !s->adc.clock) {
		if (s->adc.count) {
			s->adc.count += s->adc.count < 19;
			if (s->adc.count <= 3) {
				s->adc.command = (uint8_t) (s->adc.command << 1 | !!(lines & 0x40));
			}
			if (s->adc.count == 3) {
				s->adc.value = drawingPad(nes, s->adc.command & 1);
			}
		} else if (lines & 0x40) {
			s->adc.count = 1;
			s->adc.command = 0;
		}
	} else if (!clock && s->adc.clock) {
		int n = s->adc.count;
		if (n >= 4 && n <= 18) {
			s->adc.out = s->adc.value >> (n <= 11 ? 11 - n : n - 11) & 1;
		}
	}
	s->adc.clock = clock;
}

// The pen's tip switch is on the built-in pad's Down line
static uint8_t drawingPadLines(struct NES* nes, int port, uint8_t pad) {
	const struct OneBus* s = OB;
	if (port || nes->input.expansion != EXPANSION_VT_DRAWING) {
		return pad;
	}
	return (uint8_t) (pad | (s->adc.count && !s->adc.out ? 0x10 : 0) | (nes->input.zapperTrigger ? 0x20 : 0));
}

// An HD44780 text LCD on $410E with $4016's bit 0 on RS, bit 1 on R/W and bit 2 on E: a falling E after
// a write takes $410E (RS low a command, high a character); the busy flag reads 0
static void textLcd(struct NES* nes, uint8_t value) {
	struct OneBus* s = OB;
	bool enable = value & 4;
	if (s->text.enable && !enable && !s->text.read) {
		uint8_t d = s->extraOut[0];
		if (value & 1) {
			s->text.ram[s->text.address] = (char) d;
			s->text.address = (uint8_t) ((s->text.address & 0x40) | ((s->text.address & 0x3F) + 1) % 0x28);
		} else if (d & 0x80) {
			s->text.address = d & 0x7F;
		} else if (d == 1) {
			memset(s->text.ram, ' ', sizeof(s->text.ram));
			s->text.address = 0;
		} else if ((d & 0xFE) == 2) {
			s->text.address = 0;
		}
	}
	if (enable) {
		s->text.read = value & 2;
	}
	s->text.enable = enable;
}

// The LCD's one line of 16 characters, its halves at 0x00 and 0x40
static const char* drawingText(struct NES* nes) {
	static char line[17];
	const struct OneBus* s = OB;
	if (nes->input.expansion != EXPANSION_VT_DRAWING) {
		return NULL;
	}
	for (int i = 0; i < 16; i++) {
		char c = s->text.ram[(i & 8) << 3 | (i & 7)];
		line[i] = c >= 0x20 && c < 0x7F ? c : ' ';
	}
	return line;
}

static void drawingOut(struct NES* nes, uint8_t value) {
	if (nes->input.expansion == EXPANSION_VT_DRAWING) {
		textLcd(nes, value);
	}
}

static bool pcmWrite(struct NES* nes, uint16_t address, uint8_t value);

static void onebusWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	if (pcmWrite(nes, address, value)) {
		return;
	}
	if (address == 0x4034) {
		s->dma = value;
		// It sets the new DMA's low source byte too, unless $201D bit 0 is set
		if (!(s->r20[0xD] & 1)) {
			s->dmaLow = value & 0xF0;
		}
		return;
	}
	if (vt369(nes) && address < 0x6000 && !(address >= 0x4100 && address <= 0x410B)) {
		vt369Write(nes, address, value);
		return;
	}
	if (address == 0x412C && lines(nes)) {
		bankLines(nes, value);
		return;
	}
	if (vt32(nes) && address >= 0x410C && address < 0x6000) {
		vt32Write(nes, address, value);
		return;
	}
	if (address >= 0x4100 && address <= 0x410B) {
		int reg = address & 0xF;
		if (reg >= 1 && reg <= 4) {
			timerWrite(nes, reg, value);
		} else {
			if ((reg == 7 || reg == 8) && scramble(nes) == 2) {
				reg ^= 0xF;
			}
			int mode = mapperMode(nes);
			s->r41[reg] = value;
			if (reg == 0xB && mapperMode(nes) != mode) {
				s->mmc1Shift = 0x10;
				s->mmc1Control = 0x0C;
			}
			onebusSync(nes);
		}
		return;
	}
	if (address == 0x410D) {
		s->r410d = value;
		return;
	}
	if (address == 0x410E || address == 0x410F) {
		s->extraOut[address & 1] = value;
		if (address == 0x410F && nes->input.expansion == EXPANSION_VT_DRAWING) {
			drawingAdc(nes, value);
		}
		return;
	}
	if (address < 0x8000 || (s->r41[0xB] & 8)) {
		return;
	}
	if (mapperMode(nes)) {
		cartMapper(nes, address, value);
		return;
	}
	// MMC3's registers, onto the SoC's
	const uint8_t* targets = mmc3Order[scramble(nes)];
	bool odd = address & 1;
	switch (address & 0xE000) {
	case 0x8000:
		if (!odd) {
			s->r41[5] = value & ~0x20;
		} else if ((s->r41[5] & 7) < 6) {
			s->r20[targets[s->r41[5] & 7]] = value;
		} else {
			s->r41[((s->r41[5] & 7) == 6) != (scramble(nes) == 2) ? 7 : 8] = value;
		}
		break;
	case 0xA000:
		if (!odd) {
			s->r41[6] = (s->r41[6] & 0xFE) | (value & 1);
		}
		break;
	case 0xC000:
		timerWrite(nes, odd ? 2 : 1, value);
		return;
	case 0xE000:
		timerWrite(nes, odd ? 4 : 3, value);
		return;
	}
	onebusSync(nes);
}

// In the new modes $2004 reaches 512 bytes of OAM and $2007 the extended palette at $3C00-$3FFF (v as
// it is once the PPU has caught up with a $2006 write)
static bool vt369Port(struct NES* nes, uint16_t address) {
	if (!extended(nes, OB) || ((address & 7) != 4 && (address & 7) != 7)) {
		return false;
	}
	if ((address & 7) == 7) {
		nesPpuSync(nes);
		return (nes->ppu.v & 0x3FFF) >= 0x3C00;
	}
	return true;
}

// The next OAM byte in the new modes: $2008 bit 0 picks the half, flipping as the address wraps
static void vt369Oam(struct NES* nes, uint8_t value) {
	struct OneBus* s = OB;
	struct Ppu* ppu = &nes->ppu;
	if (s->r2008 & 1) {
		nes->cart.wram[EXT_OAM | ppu->oamAddr] = value;
	} else {
		ppu->oam[ppu->oamAddr] = value;
	}
	if (++ppu->oamAddr == 0) {
		s->r2008 ^= 1;
	}
}

// A VT32's $2007 at $3E00-$3EFF, which reaches the extended palette's first half (v as it is once the PPU
// has caught up)
static bool vt32Port(struct NES* nes, uint16_t address) {
	if ((address & 0x17) != 7 || !vt32Ram(nes)) {
		return false;
	}
	nesPpuSync(nes);
	return (nes->ppu.v & 0x3F00) == 0x3E00;
}

// $2010-$201F, mirrored every $20; a VT369's take all of $2008-$3FFF, not mirrored
// A VT32 or VT42xx has the PPU at $2000-$2007 alone, with no mirrors past it
static bool unmirrored(const struct NES* nes, uint16_t address) {
	return OB->wiring && (address & 0x1FF8) != 0 && (address & 0x1FF0) != 0x0010;
}

static bool onebusOwnsRegister(struct NES* nes, uint16_t address) {
	if (!vt369(nes)) {
		return (address & 0x10) != 0 || vt32Port(nes, address) || unmirrored(nes, address);
	}
	return (address & 0x1FF8) != 0 || vt369Port(nes, address);
}

// A VT369's name tables at $3000-$3FFF, as the PPU's $2000-$2FFF
static uint8_t* vt369Nametable(struct NES* nes, uint16_t address) {
	uint16_t v = 0x2000 | (address & 0xFFF);
	return &nes->chrPages[v >> 10][v & 0x3FF];
}

// The LCD panel $2040-$2049 set up: $2040 its width and $2043 half its height. It shows the picture's
// top-left at one pixel a pixel unless $2042 or $2044 has it drop pixels to fit the whole picture.
static bool lcdPanel(const uint8_t* r) {
	return r[0] && r[3] && r[3] < 120;
}

static bool lcdWindow(const uint8_t* r) {
	return lcdPanel(r) && !r[2] && r[4] == 0xFF;
}

// $2010-$201F, which the PPU doesn't see, and a VT369's other registers
static void onebusRegisterWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	if (vt369(nes) && !(address & 0x1FF8) && vt369Port(nes, address)) {
		struct Ppu* ppu = &nes->ppu;
		if ((address & 7) == 4) {
			vt369Oam(nes, value);
		} else {
			nes->cart.wram[EXT_PALETTE | (ppu->v & 0x3FF)] = value;
			ppu->v = (ppu->v + (ppu->increment32 ? 32 : 1)) & 0x7FFF;
		}
		return;
	}
	if (vt369(nes) && (address & 0x1FF8) && (address & 0x1FF0) != 0x0010) {
		if (address == 0x2008) {
			s->r2008 = value;
		} else if (address >= 0x2020 && address <= 0x2024) {
			s->r202x[address - 0x2020] = value;
		} else if (address >= 0x2040 && address <= 0x2049) {
			s->r204x[address - 0x2040] = value;
			if (address == 0x2049) {
				s->lcd = lcdWindow(s->r204x);
			}
		} else if (address == 0x2050) {
			s->r2050 = value;
			nes->frameNmi = nes->frameNmi && (value & 1);
		} else if (address >= 0x3000) {
			nametableWrite(nes, 0x2000 | (address & 0xFFF), value);
		}
		return;
	}
	if (unmirrored(nes, address)) {
		return;
	}
	if (vt32Port(nes, address)) {
		struct Ppu* ppu = &nes->ppu;
		nes->cart.wram[EXT_PALETTE | (ppu->v & 0xFF)] = value;
		ppu->v = (ppu->v + (ppu->increment32 ? 32 : 1)) & 0x7FFF;
		return;
	}
	if (address & 0x10) {
		s->r20[register20(nes, address)] = value;
		onebusSync(nes);
	} else if ((address & 7) == 7 && (nes->ppu.v & 0x3F00) == 0x3F00) {
		paletteWrite(nes, s, nes->ppu.v & 0xFF, value);
	} else if ((address & 7) == 7 && (s->r41[6] & 2) && (nes->ppu.v & 0x3FFF) >= 0x2000) {
		nametableWrite(nes, nes->ppu.v, value);
	}
}

// $4014 with $4034 set: 16 to 256 bytes from anywhere in a page, to OAM or VRAM, all at once as MAME has
// it (VRAM through the CPU's cycles would run past vblank). NTSC chips writing the palette skip the
// first byte unless $2011 bit 7 is set
static bool onebusDma(struct NES* nes, uint8_t page) {
	struct OneBus* s = OB;
	if (!s->dma) {
		return false;
	}
	struct Ppu* ppu = &nes->ppu;
	static const int lengths[8] = { 256, 256, 256, 256, 16, 32, 64, 128 };
	int length = lengths[s->dma >> 1 & 7];
	uint16_t from = (uint16_t) (page << 8 | (s->dma & 0xF0));
	// A VT369 in its fast mode ($411C bit 7): 2-256 bytes from $4024's low byte
	if (vt369(nes) && (s->r41x[0x1C] & 0x80)) {
		length = 1 << ((s->dma >> 1 & 7) ? (s->dma >> 1 & 7) : 8);
		from = (uint16_t) (page << 8 | s->dmaLow);
	}
	bool vram = s->dma & 1;
	// The $2006 writes before it may still be on their way to v
	nesPpuSync(nes);
	if (vram && nes->region == REGION_NTSC && !vt09(nes) && (ppu->v & 0x3F00) == 0x3F00 && !(s->r20[1] & 0x80)) {
		length--;
		from++;
	}
	bool ext = extended(nes, s);
	for (int i = 0; i < length; i++) {
		nes->cpu.addressBus = (uint16_t) (from + i);
		uint8_t value = busRead(nes, nes->cpu.addressBus);
		if (!vram) {
			if (ext) {
				vt369Oam(nes, value);
			} else {
				ppu->oam[ppu->oamAddr++] = value;
			}
			continue;
		}
		uint16_t v = ppu->v & 0x3FFF;
		if (ext && v >= 0x3C00) {
			nes->cart.wram[EXT_PALETTE | (v & 0x3FF)] = value;
		} else if ((v & 0x3F00) == 0x3E00 && vt32Ram(nes)) {
			nes->cart.wram[EXT_PALETTE | (v & 0xFF)] = value;
		} else if (v >= 0x3F00) {
			ppu->palette[v & ((v & 3) == 0 ? 0x0F : 0x1F)] = value & 0x3F;
			paletteWrite(nes, s, v & 0xFF, value);
		} else if (v >= 0x2000 && (s->r41[6] & 2)) {
			nametableWrite(nes, v, value);
		} else if (nes->chrWritable[v >> 10] && nes->chrPages[v >> 10]) {
			nes->chrPages[v >> 10][v & 0x3FF] = value;
		}
		ppu->v = (ppu->v + (ppu->increment32 ? 32 : 1)) & 0x7FFF;
	}
	return true;
}

// A VT369's registers past the VT03's, as MAME has them: the multiplier and divider, the sound RAM (0
// while $4162 is 0), latches read back, the ports ($4148 and $4150 their directions), $415C (a menu
// waits for its top bits), $418A (random), the serial port ready
static uint8_t vt369Read(struct NES* nes, uint16_t address) {
	struct OneBus* s = OB;
	if (address >= 0x4800 && address <= 0x4FFF) {
		nesBoardSync(nes);
		return s->r41x[0x62] ? nes->cart.wram[0x2800 | (address & 0x7FF)] : 0;
	}
	if (vt369Lcd(nes) && address == 0x414F) {
		return portRead((uint8_t) (lcdData(s) | 0xE0), s->r41x[0x4F], s->r41x[0x4C]);
	}
	if ((address == 0x4138 || address == 0x4139) && (s->bank == 4 || s->protection == 4)) {
		uint8_t in = s->protection == 4 ? (s->chip.out ? 0x08 : 0) | (s->bank == 7 && s->ee.out) : 0xFF;
		return address == 0x4138 ? s->r41x[0x38] : portRead(in, s->r41x[0x39], s->r41x[0x38]);
	}
	if (address >= 0x4130 && address <= 0x413D) {
		int alu = address <= 0x4137 ? address - 0x4130 : address - 0x4138;
		return alu < 6 ? s->alu[alu] : 0;
	}
	switch (address) {
	case 0x411F: case 0x4144: case 0x4145: case 0x4146: case 0x4147: case 0x4148: case 0x414C: case 0x414D:
	case 0x414E: case 0x414F: case 0x4150: case 0x4155: case 0x4156: case 0x4157: case 0x415A: case 0x415B:
		return s->r41x[address & 0xFF];
	case 0x414A: case 0x414B: case 0x4152: case 0x4153: {
		// The ports: what the chip on them drives, else high
		uint8_t in = 0xFF;
		if (vt369Eeprom(nes) && s->bank != 7 && address == 0x4153) {
			in = s->ee.out ? 0xFF : 0xF7;
		} else if ((s->protection == 1 || s->protection == 3) && address == 0x4153) {
			in = s->chip.out ? (s->protection == 1 ? 0x02 : 0x20) : 0;
		} else if (s->protection == 2 && address == 0x414B) {
			in = s->chip.out ? 0x10 : 0;
		} else if (s->bank == CODE_CHIP && address == 0x414B) {
			in = s->ee.out ? 0xFF : 0xBF;
		}
		return portRead(in, s->r41x[address & 0xFF], s->r41x[address < 0x4150 ? 0x48 : 0x50]);
	}
	case 0x415C:
		return 0xF0;
	case 0x418A:
		return inputNoise(nes);
	case 0x4199:
		return 0x02;
	}
	if (vt369Lcd(nes) && address == 0x41E7) {
		return portRead((uint8_t) (lcdData(s) >> 3 | 0xE3), s->r41x[0xE7], s->r41x[0xE4]);
	}
	if (address >= 0x41E4 && address <= 0x41EB) {
		return s->r41x[address & 0xFF];
	}
	if (address >= 0x41B0 && address <= 0x41BF) {
		return address == 0x41B7 ? 0x04 : 0;
	}
	return nes->cpu.openBus;
}

// $4100-$410B read back; $4119 has the region (bit 3 PAL, bit 4 50 Hz)
static uint8_t onebusRead(struct NES* nes, uint16_t address) {
	if (address >= 0x4100 && address <= 0x410B) {
		return OB->r41[address & 0xF];
	}
	if (address == 0x4119) {
		return nes->region == REGION_NTSC || vt32(nes) ? 0 : 0x18;
	}
	// Which of a VT32's sample voices play
	if (address == 0x4014 && OB->isVt32) {
		nesBoardSync(nes);
		return (uint8_t) ((nes->cpu.openBus & 0xFC) | OB->pcm[0].playing | OB->pcm[1].playing << 1);
	}
	// The extra ports set as outputs read back what was written
	if (address == 0x410E || address == 0x410F) {
		const struct OneBus* s = OB;
		int ports = s->r410d >> (address & 1) * 4;
		uint8_t out = ((ports & 3) == 3 ? 0x0F : 0) | ((ports >> 2 & 3) == 3 ? 0xF0 : 0);
		return (uint8_t) ((inputExtraPins(nes, address & 1) & ~out) | (s->extraOut[address & 1] & out));
	}
	// A VT32's latches and random byte; MAME's VT32 and VT42xx read 0 from the rest (the cartridge switches
	// on $412C-$412D among them)
	if (lines(nes) && address >= 0x4020 && address < 0x6000) {
		if (vt32(nes) && address == 0x4132) {
			return OB->r4132;
		}
		if (vt32(nes) && address == 0x4134) {
			return OB->r4134;
		}
		if (address == 0x412C && lines(nes) == 6) {
			return 0x04;
		}
		return vt32(nes) && address == 0x414A ? inputNoise(nes) : 0;
	}
	return vt369(nes) ? vt369Read(nes, address) : nes->cpu.openBus;
}

static uint8_t onebusRegisterRead(struct NES* nes, uint16_t address) {
	struct OneBus* s = OB;
	if (vt369(nes) && !(address & 0x1FF8)) {
		struct Ppu* ppu = &nes->ppu;
		if ((address & 7) == 4) {
			return s->r2008 & 1 ? nes->cart.wram[EXT_OAM | ppu->oamAddr] : ppu->oam[ppu->oamAddr];
		}
		uint8_t value = nes->cart.wram[EXT_PALETTE | (ppu->v & 0x3FF)];
		ppu->v = (ppu->v + (ppu->increment32 ? 32 : 1)) & 0x7FFF;
		return value;
	}
	if (vt369(nes) && (address & 0x1FF0) != 0x0010) {
		if (address == 0x2008) {
			return s->r2008;
		}
		if (address >= 0x2020 && address <= 0x2024) {
			return s->r202x[address - 0x2020];
		}
		return address >= 0x3000 ? *vt369Nametable(nes, address) : nes->cpu.openBus;
	}
	if (unmirrored(nes, address)) {
		return 0;
	}
	if (vt32Port(nes, address)) {
		struct Ppu* ppu = &nes->ppu;
		uint8_t value = ppu->readBuffer;
		ppu->readBuffer = nes->cart.wram[EXT_PALETTE | (ppu->v & 0xFF)];
		ppu->v = (ppu->v + (ppu->increment32 ? 32 : 1)) & 0x7FFF;
		return value;
	}
	return s->r20[register20(nes, address)];
}

// The timer counts at dot 0 of lines 1-240, as each of lines 0-239 ends; past 0 it starts over from $4101
static int onebusIrqQuietDots(struct NES* nes) {
	struct OneBus* s = OB;
	if (s->running != 1 || !s->irqOn || (nes->cpu.irqLine & IRQ_MAPPER)) {
		return 1 << 20;
	}
	int const line = nes->ppu.scanline, dot = nes->ppu.dot;
	int const pre = nes->region == REGION_NTSC ? 261 : 311;
	int first = line + 1, toFirst = 341 - dot;
	if (line >= 0xF0) {
		first = 1;
		toFirst += (pre - line + 1) * 341;
	}
	int target = first + (s->timer >= 0 ? s->timer : s->r41[1]);
	target = target <= 0xF0 ? target : 0xF1;
	int const quiet = toFirst + (target - first) * 341 - 2;
	return quiet > 0 ? quiet : 0;
}

// Whether the PPU's sprite 0 test may need the tiles of vtLine() on a line: 16-colour or in extended
// banks, and sprite 0 on it (its patterns fetched the line before) with no hit yet
static bool zeroLine(const struct NES* nes, const struct OneBus* s, int line) {
	const struct Ppu* ppu = &nes->ppu;
	return (s->r20[0] & 0x1E) && !extended(nes, s) && line < 240 && !ppu->hit && line >= ppu->oam[0] &&
		line <= ppu->oam[0] + (ppu->tall ? 16 : 8);
}

static void onebusScanline(struct NES* nes, int line) {
	struct OneBus* s = OB;
	bool shown = nes->ppu.showBg || nes->ppu.showSprites;
	nes->ppuReadHook = s->chrSwap || zeroLine(nes, s, line);
	// The LCD's frame signal, at the end of each whole frame it has sent
	if (line == 0) {
		nes->frameNmi = vt369Lcd(nes) && (s->r2050 & 1);
	}
	if (s->running && line >= 1 && line <= 0xF0) {
		s->timer = (int16_t) ((s->timer < 0 ? s->r41[1] : s->timer) - 1);
		if (s->timer < 0 && s->irqOn) {
			if (!shown) {
				s->running = 2;
			} else if (s->running == 1) {
				nesSetIrq(nes, IRQ_MAPPER, true);
			}
		}
	}
	if (line > 0 && s->lineAt == line - 1) {
		if (extended(nes, s)) {
			vt369Line(nes, s, line - 1);
		} else if ((s->r20[0] & 0x9E) || tiles16(s) || sprites32(s)) {
			vtLine(nes, s, line - 1);
		}
	}
	// v has this line's first two tiles fetched already
	uint16_t v = nes->ppu.v;
	for (int i = 0; i < 2; i++) {
		v = (v & 0x1F) ? v - 1 : (v | 0x1F) ^ 0x400;
	}
	s->lineV = v;
	s->lineX = nes->ppu.fineX;
	s->lineAt = shown ? (int16_t) line : -1;
}

static void onebusReset(struct NES* nes, bool hard) {
	struct OneBus* s = OB;
	buildSpread();
	// The chip's own SDK sample reads RAM it never wrote, expecting it zero (as MAME starts it)
	if (hard) {
		memset(nes->ram, 0, sizeof(nes->ram));
		if (nes->cart.wramSize >= 0x3000) {
			memset(nes->cart.wram + 0x2000, 0, nes->cart.wramSize >= 0x4000 ? 0x2000 : 0x800);
		}
		if (nes->cart.wramSize >= 0x5000) {
			memset(nes->cart.wram + EXT_PALETTE, 0, 0x1000);
		}
		if (nes->cart.wramSize >= 0x7000) {
			memset(nes->cart.wram + 0x5000, 0, 0x2000);
		}
	}
	memset(s, 0, sizeof(*s));
	s->wiring = (uint8_t) lines(nes);
	s->isVt32 = vt32(nes);
	s->bank = (uint8_t) vt369Bank(nes);
	s->protection = (uint8_t) vt369Protection(nes);
	nes->frameNmi = false;
	s->ee.out = vt369Eeprom(nes) || s->bank == CODE_CHIP;
	if (hard && vt369Eeprom(nes)) {
		// The EEPROM is the save, blank until the game writes it
		nes->cart.battery = true;
		nes->cart.batterySize = 0;
		memset(nes->cart.wram + EEPROM, 0xFF, 512);
	}
	nes->ram4k = ram4k(nes);
	nes->internalRom = vt369(nes) && nes->cart.wramSize >= 0x5000;
	nes->opcodeKey = nes->nextKey = 0;
	nes->ppuReadHook = false;
	if (vt32(nes)) {
		nes->cpu.opcodeSwap = OPCODE_SWAP_XOR;
		s->mmc1Shift = 0x10;
		s->mmc1Control = 0x0C;
	}
	if (nes->internalRom) {
		if (nes->cart.misc && nes->cart.miscSize >= 0x1000) {
			memcpy(nes->cart.wram + 0x3000, nes->cart.misc, 0x1000);
		} else {
			memset(nes->cart.wram + 0x3000, 0, 0x1000);
		}
		// A scrambling chip starts with its opcode swap on
		nes->cpu.opcodeSwap &= OPCODE_SWAP_KIND;
	}
	s->r41[8] = 1;
	s->r41[9] = 2;
	if (vt369(nes)) {
		// The pattern banks in order: a menu picks its 8 KB by $201A alone
		static const uint8_t banks[6] = { 4, 5, 6, 7, 0, 2 };
		memcpy(&s->r20[2], banks, sizeof(banks));
	}
	s->lineAt = -1;
	nesSetIrq(nes, IRQ_MAPPER, false);
	wram8(nes);
	nes->readHooks |= 1 << 4;
	onebusSync(nes);
}

static bool onebusLoaded(struct NES* nes, const uint8_t* extra) {
	(void) extra;
	static const struct StateBool bools[] = { STATE_BOOL(struct OneBus, irqOn),
		STATE_BOOL(struct OneBus, sound.running), STATE_BOOL(struct OneBus, sound.irq), STATE_BOOL(struct OneBus, sound.jammed),
		STATE_BOOL(struct OneBus, sound.idle), STATE_BOOL(struct OneBus, sound.marked), STATE_BOOL(struct OneBus, sound.wrote),
		STATE_BOOL(struct OneBus, chrSwap), STATE_BOOL(struct OneBus, chip.answering), STATE_BOOL(struct OneBus, chip.out),
		STATE_BOOL(struct OneBus, chip.clock), STATE_BOOL(struct OneBus, chip.select),
		STATE_BOOL(struct OneBus, lcdLow), STATE_BOOL(struct OneBus, ee.scl), STATE_BOOL(struct OneBus, ee.sda),
		STATE_BOOL(struct OneBus, ee.out), STATE_BOOL(struct OneBus, adc.clock), STATE_BOOL(struct OneBus, adc.out),
		STATE_BOOL(struct OneBus, pcm[0].playing), STATE_BOOL(struct OneBus, pcm[1].playing),
		STATE_BOOL(struct OneBus, adpcm[0].on), STATE_BOOL(struct OneBus, adpcm[0].half),
		STATE_BOOL(struct OneBus, adpcm[1].on), STATE_BOOL(struct OneBus, adpcm[1].half),
		STATE_BOOL(struct OneBus, text.enable), STATE_BOOL(struct OneBus, text.read) };
	stateBools(OB, bools, sizeof(bools) / sizeof(bools[0]));
	struct VtSound* c = &OB->sound;
	c->turn = c->turn <= 0 && !c->idle ? 0 : c->turn < 2 ? 2 : c->turn > 0x1000 ? 0x1000 : c->turn;
	c->since = c->since < 0 ? 0 : c->since > 0x1000 ? 0x1000 : c->since;
	c->ahead = c->ahead < 0 ? 0 : c->ahead > 0x1000 << 16 ? 0x1000 << 16 : c->ahead;
	c->timer = c->timer < 0 ? 0 : c->timer > 21477272 ? 21477272 : c->timer;
	OB->lcd = OB->lcd && lcdWindow(OB->r204x);
	OB->outer &= 0xC000;
	OB->outerChr &= 0x8000;
	OB->wiring = (uint8_t) lines(nes);
	OB->isVt32 = vt32(nes);
	OB->bank = (uint8_t) vt369Bank(nes);
	OB->protection = (uint8_t) vt369Protection(nes);
	nes->frameNmi = nes->frameNmi && vt369Lcd(nes);
	OB->chip.command &= 0xFFFFF;
	OB->chip.late = OB->chip.late <= 2 ? OB->chip.late : 0;
	OB->ee.address &= 0x1FF;
	OB->ee.mode = OB->ee.mode <= EE_ACK_IN ? OB->ee.mode : EE_IDLE;
	OB->ee.next = OB->ee.next <= EE_ACK_IN ? OB->ee.next : EE_IDLE;
	OB->ee.count = OB->ee.count <= 8 ? OB->ee.count : 0;
	OB->chip.bits = OB->chip.bits <= 20 ? OB->chip.bits : 0;
	OB->adc.count = OB->adc.count <= 19 ? OB->adc.count : 0;
	OB->text.address &= 0x7F;
	for (int i = 0; i < 2; i++) {
		OB->pcm[i].address &= 0x1FFFFFFF;
		// Only for a voice that plays: a state loaded saves back the same, as netplay's checks need
		OB->pcm[i].wait = OB->pcm[i].playing && !OB->pcm[i].wait ? 1 : OB->pcm[i].wait;
		OB->adpcm[i].level = OB->adpcm[i].level > 2047 ? 2047 : OB->adpcm[i].level < -2048 ? -2048 : OB->adpcm[i].level;
		OB->adpcm[i].step = OB->adpcm[i].step <= ADPCM_LAST ? OB->adpcm[i].step : ADPCM_LAST;
	}
	OB->chrSwap = OB->chrSwap && vt32(nes);
	nes->ppuReadHook = OB->chrSwap;
	nes->ram4k = ram4k(nes);
	return true;
}

// The pattern data with $411E's bits swapped, from a VT32's flash
// The pattern data as a VT32 swaps it, or on sprite 0's lines the tiles vtLine() draws, for the PPU's hit:
// a 16-colour pixel counts by any of its planes
static uint8_t onebusPpuRead(struct NES* nes, uint16_t address) {
	const struct OneBus* s = OB;
	const struct Ppu* ppu = &nes->ppu;
	if (address < 0x2000 && (ppu->showBg || ppu->showSprites) && zeroLine(nes, s, ppu->scanline)) {
		uint8_t const mode = s->r20[0];
		if (ppu->spriteFetch) {
			int const eva = ppu->oam[2] >> 2 & 7;
			uint8_t const low = vtFetch(nes, s, address, false, mode & 4, mode & 8, eva);
			return mode & 4 ? low | vtFetch(nes, s, address, true, true, mode & 8, eva) : low;
		}
		int const eva = tileEva(s, tileAttribute(nes, ppu->v));
		uint8_t const low = vtFetch(nes, s, address, false, mode & 2, mode & 0x10, eva);
		return mode & 2 ? low | vtFetch(nes, s, address, true, true, mode & 0x10, eva) : low;
	}
	uint8_t value = nes->chrPages[address >> 10 & 15][address & 0x3FF];
	return address < 0x2000 && !chrRam(nes, OB) ? swapped(value) : value;
}

const struct Board boardOneBus = {
	.name = "OneBus", .oamAttributeBits = true, .reset = onebusReset, .write = onebusWrite, .read = onebusRead, .sync = onebusSync, .loaded = onebusLoaded,
	.registerWrite = onebusRegisterWrite, .registerRead = onebusRegisterRead, .ownsRegister = onebusOwnsRegister, .ppuRead = onebusPpuRead,
	.scanline = onebusScanline, .irqQuietDots = onebusIrqQuietDots, .scanlineBlank = true, .spriteDma = onebusDma,
	.stateSize = sizeof(struct OneBus),
	.out = drawingOut, .padLines = drawingPadLines, .text = drawingText,
};

static uint8_t* vt369BatteryRam(struct NES* nes, size_t* size) {
	if (!vt369Eeprom(nes)) {
		return NULL;
	}
	*size = 512;
	return nes->cart.wram + EEPROM;
}

static void vt369Screen(struct NES* nes, int* width, int* height, bool* whole) {
	const struct OneBus* s = OB;
	bool panel = s->lcd || lcdPanel(s->r204x);
	*width = panel ? s->r204x[0] : 0;
	*height = panel ? s->r204x[3] * 2 : 0;
	*whole = panel && !s->lcd;
}

static int voiceLevel(const struct OneBus* s, int i) {
	return s->adpcm[i].on ? s->adpcm[i].level : s->pcm[i].level * 16;
}

// The next sample of a voice's 4-bit form, IMA ADPCM with smaller moves between its steps: false at its end
static bool adpcmNext(struct OneBus* s, int i, uint8_t byte) {
	static const uint16_t steps[ADPCM_LAST + 1] = { 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41,
		45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
		494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552 };
	static const int8_t moves[8] = { -1, -1, -1, -1, 1, 2, 4, 6 };
	if (!s->adpcm[i].half) {
		if (byte == 0xFF && s->adpcm[i].zeros >= 2) {
			return false;
		}
		s->adpcm[i].zeros = byte ? 0 : s->adpcm[i].zeros < 2 ? s->adpcm[i].zeros + 1 : 2;
	}
	int const code = s->adpcm[i].half ? byte & 15 : byte >> 4, step = steps[s->adpcm[i].step];
	int const change = (step >> 3) + (code & 4 ? step : 0) + (code & 2 ? step >> 1 : 0) + (code & 1 ? step >> 2 : 0);
	int const level = s->adpcm[i].level + (code & 8 ? -change : change), next = s->adpcm[i].step + moves[code & 7];
	s->adpcm[i].level = (int16_t) (level > 2047 ? 2047 : level < -2048 ? -2048 : level);
	s->adpcm[i].step = (uint8_t) (next < 0 ? 0 : next > ADPCM_LAST ? ADPCM_LAST : next);
	s->adpcm[i].half = !s->adpcm[i].half;
	return true;
}

// A VT32's sample voices, from the flash past the program banks: unsigned bytes up to an $FF, or the
// 4-bit form, the high nibble first, up to 00 00 FF
static void vt32Cycles(struct NES* nes, int cycles) {
	struct OneBus* s = OB;
	cartLevelsStart(nes, cycles);
	while (cycles > 0) {
		int run = cycles;
		for (int i = 0; i < 2; i++) {
			if (s->pcm[i].playing && s->pcm[i].wait < run) {
				run = s->pcm[i].wait;
			}
		}
		// Each voice at the DMC's full scale
		cartLevelsPut(nes, (voiceLevel(s, 0) + voiceLevel(s, 1)) * 11 / 2, run);
		cycles -= run;
		for (int i = 0; i < 2; i++) {
			if (!s->pcm[i].playing) {
				continue;
			}
			s->pcm[i].wait -= (uint16_t) run;
			if (s->pcm[i].wait) {
				continue;
			}
			uint32_t const at = flashPage(s, s->pcm[i].address >> 10) << 10 | (s->pcm[i].address & 0x3FF);
			uint8_t const value = nes->cart.prg[at % nes->cart.prgSize];
			if (s->adpcm[i].on ? !adpcmNext(s, i, value) : value == 0xFF) {
				s->pcm[i].playing = false;
				continue;
			}
			if (!s->adpcm[i].on) {
				s->pcm[i].level = (int8_t) (value ^ 0x80);
			}
			s->pcm[i].address = (s->pcm[i].address + !s->adpcm[i].half) & 0x1FFFFFFF;
			s->pcm[i].wait = (uint16_t) (i ? s->pcmRate + 1 : nesDmcPeriod(nes));
		}
	}
}

// $4031 and $4038 the voices' levels, $4032 the second one's rate (the first has the DMC's), $4012,
// $4035 and $4036 the address in 64-byte steps (its low 8, next 7 and top 8 bits), $4033 the voices on:
// bit 7 both, bits 4 and 3 each. One still playing goes on, one off starts from the address. With bit 6
// in place of bit 7 it starts the 4-bit form and leaves the other voice alone; $4039's bits 4 and 3 stop.
static bool pcmWrite(struct NES* nes, uint16_t address, uint8_t value) {
	struct OneBus* s = OB;
	if (!s->isVt32 || address < 0x4031 || address > 0x4039 || address == 0x4034 || address == 0x4037) {
		return false;
	}
	nesBoardSync(nes);
	switch (address) {
	case 0x4031: case 0x4038:
		s->pcm[address == 0x4038].level = (int8_t) (value ^ 0x80);
		s->adpcm[address == 0x4038].on = s->adpcm[address == 0x4038].on && s->pcm[address == 0x4038].playing;
		break;
	case 0x4032:
		s->pcmRate = value;
		break;
	case 0x4035: case 0x4036:
		s->pcmHigh[address - 0x4035] = value;
		break;
	case 0x4039:
		for (int i = 0; i < 2; i++) {
			s->pcm[i].playing = s->pcm[i].playing && !(value & (0x10 >> i));
		}
		break;
	default:
		for (int i = 0; i < 2; i++) {
			bool const packed = !(value & 0x80) && (value & 0x40);
			bool const on = (value & 0xC0) && (value & (0x10 >> i));
			if (packed && !on) {
				continue;
			}
			if (on && !s->pcm[i].playing) {
				memset(&s->adpcm[i], 0, sizeof(s->adpcm[i]));
				s->adpcm[i].on = packed;
				s->pcm[i].address = (uint32_t) s->pcmHigh[1] << 21 | (uint32_t) (s->pcmHigh[0] & 0x7F) << 14 |
					(uint32_t) nes->apu.dmc.startRegister << 6;
				s->pcm[i].wait = 1;
			}
			s->pcm[i].playing = on;
		}
	}
	return true;
}

static void vt369Cycles(struct NES* nes, int cycles) {
	struct OneBus* s = OB;
	struct VtFlash flash = { (uint32_t) relative(s) << 13, s->bank ? flashWindow(s) << 10 | 0x3FF : UINT32_MAX,
		flashHigh(s) << 10 };
	vtSoundRun(&s->sound, nes, cycles, flash);
}

static int vt369Quiet(struct NES* nes) {
	(void) nes;
	return 0xFFFE;
}

static int32_t vt369AudioSum(struct NES* nes, uint64_t first, uint64_t last, float sides[2]) {
	(void) nes;
	return cartLevelsSum(first, last, sides);
}

// A VT369, with its sound CPU
const struct Board boardVt32 = {
	.name = "OneBus", .oamAttributeBits = true, .reset = onebusReset, .write = onebusWrite, .read = onebusRead, .sync = onebusSync, .loaded = onebusLoaded,
	.registerWrite = onebusRegisterWrite, .registerRead = onebusRegisterRead, .ownsRegister = onebusOwnsRegister, .ppuRead = onebusPpuRead,
	.scanline = onebusScanline, .irqQuietDots = onebusIrqQuietDots, .scanlineBlank = true, .spriteDma = onebusDma,
	.cpuCycles = vt32Cycles, .cpuQuiet = vt369Quiet, .audioSum = vt369AudioSum,
	.stateSize = sizeof(struct OneBus),
};

const struct Board boardVt369 = {
	.name = "OneBus", .oamAttributeBits = true, .reset = onebusReset, .write = onebusWrite, .read = onebusRead, .sync = onebusSync, .loaded = onebusLoaded,
	.registerWrite = onebusRegisterWrite, .registerRead = onebusRegisterRead, .ownsRegister = onebusOwnsRegister, .ppuRead = onebusPpuRead,
	.blankAt2000 = true, .scanline = onebusScanline, .irqQuietDots = onebusIrqQuietDots, .scanlineBlank = true, .spriteDma = onebusDma,
	.cpuCycles = vt369Cycles, .cpuQuiet = vt369Quiet, .audioSum = vt369AudioSum, .screen = vt369Screen,
	.batteryRam = vt369BatteryRam, .stateSize = sizeof(struct OneBus),
};
