/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_NES_NES_H
#define ARQ_NES_NES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A pointer into this run's memory, given 8 bytes on every host so save states have one layout
#define RUN_POINTER(declaration, slot) union { declaration; uint64_t slot; }

// The machine: CPU, PPU, APU, DMA, controllers and the cartridge's board, stepped one CPU cycle at a
// time with the PPU caught up on a shared master clock.

enum Region { REGION_NTSC, REGION_PAL, REGION_DENDY };

enum Mirroring { MIRROR_HORIZONTAL, MIRROR_VERTICAL, MIRROR_SCREEN_A, MIRROR_SCREEN_B, MIRROR_FOUR };

enum { NES_WIDTH = 256, NES_HEIGHT = 240 };

// Interrupt sources that share the CPU's IRQ line.
enum { IRQ_FRAME = 1, IRQ_DMC = 2, IRQ_MAPPER = 4, IRQ_FDS = 8, IRQ_DUAL = 16 };

struct NES;

// Opcode bits a scrambled one-chip NES swaps as it fetches them, or a VT32's key it XORs them with
enum { OPCODE_SWAP_NONE, OPCODE_SWAP_5_6, OPCODE_SWAP_1_4, OPCODE_SWAP_XOR, OPCODE_SWAP_4_5, OPCODE_SWAP_6_7_1_2,
	OPCODE_SWAP_4_5_1_2, OPCODE_SWAP_6_7, OPCODE_SWAP_KIND = 7, OPCODE_SWAP_OTHER = 0x40, OPCODE_SWAP_OFF = 0x80 };

struct Cpu {
	uint16_t pc;
	uint8_t a, x, y, s, p;
	// A scrambled one-chip NES's opcode fetch (OPCODE_SWAP_*), with bit 7 set while it's switched off and
	// bit 6 while it swaps bits 6-7 and 1-2 instead
	uint8_t opcodeSwap;
	uint64_t cycles;
	uint8_t irqLine;
	// Interrupts as polled at the end of a CPU cycle, that cycle's and the one before's: an NMI edge not
	// yet taken, and an IRQ that would be taken
	bool needNmi, prevNeedNmi;
	bool runIrq, prevRunIrq;
	bool jammed;
	// The 6502's own address bus: a DMA leaves it on the read the CPU halted at
	uint16_t addressBus;
	// The external data bus (open bus) and the 2A03's internal one, which $4015 reads drive alone
	uint8_t openBus, internalBus;
	// The PPU's NMI output as the last cycle sampled it, on or off: an NMI is its change to on
	bool nmiSampled;
};

// The 2C02 as TriCNES models it: a full step every dot and a half step between, the $2007 latch
// chain, the multiplexed address bus with its octal latch, and sprite evaluation dot by dot.
struct Ppu {
	int scanline, dot;
	bool oddFrame, skippedDot;
	uint64_t frame, dots;
	bool resetting;

	bool nmiEnabled, increment32, tall, spriteTable, bgTable;
	bool showBg, showSprites, showBgLeft, showSpritesLeft, gray, emphRed, emphGreen, emphBlue;
	bool showBgDelayed, showSpritesDelayed, showBgInstant, showSpritesInstant;
	uint8_t renderingCounter;

	bool vblank, hit, hitDelayed, pendingHit, pendingHit2, overflow, overflowDelayed, canHit;
	bool vset, vsetLatch1, vsetLatch2, pendingVblank, read2002;

	uint16_t v, t;
	uint8_t fineX;
	bool w;
	uint8_t readBuffer;
	uint8_t bus;
	uint64_t busRefresh[8];
	uint16_t addressBus;
	uint8_t octalLatch;
	bool ale;

	uint8_t delay2005, value2005, delay2006;
	uint16_t value2006, value2006Before;
	bool copyV;
	uint8_t delay2001, delay2001Emphasis, delay2001Oam, value2001;
	bool wasRendering2001;

	// $2007: the read and write latch chains
	bool rd, rdSR, rdL[5], pdRb, readAle, ppuRead;
	bool wr, wrSR, wrL[5], dbPar, writeAle, tstepLatch, blnkLatch, paletteEnable, ppuWrite;
	uint8_t writeData;

	uint16_t parNt, parAt, parChr;
	uint8_t renderTemp;
	bool commitNt, commitAt, commitLo, commitHi;
	uint8_t attribute, lowPlane, highPlane, attrLatch;
	uint16_t bgL, bgH, atL, atH;

	uint8_t oam[256], oam2[32];
	uint8_t oamAddr, oam2Addr, oam2Reset;
	bool oam2Overflowed;
	uint8_t oamBufferIn, oamBuffer, oamLatch;
	uint16_t verticalOffset;
	uint8_t evalTick;
	bool nineObjects, oamAddrOverflowed, corruptedOdd, nextHasZero, hasZero;
	uint8_t spriteL[8], spriteH[8], spriteAttr[8], spriteX[8], spriteCounter[8];
	uint8_t spritePattern, spriteAttrNow;

	bool corruptOnDisable, corruptOnDisableInstant, corruptOnEnable, pendingCorrupt;
	uint8_t corruptIndex;

	uint8_t dotColor, prev1, prev2, prev3;

	// The fast model (ppu-fast.c): tile latches, and the next line's sprites as pixels
	uint8_t ntLatch, atLatch, loLatch, hiLatch;
	uint8_t lineSprites[256];
	bool lineHasSprites, lineHasZero;
	uint8_t nextCount;
	bool nextZero;
	uint8_t hitDelay;
	// The sprite pattern fetches are under way, for boards with separate sprite CHR banks
	bool spriteFetch;
	// Balanced: the dot (less 1) whose evaluation found a ninth sprite; $2002 shows it from the next
	// (overflowDelayed until then)
	uint8_t overflowAt;
	// The master clock of the dot being stepped
	uint64_t dotTick;
	// $2007 reads and writes going through the PPU: how many dots in (0 for none) and the address
	uint8_t vramReadStep, vramWriteStep;
	uint16_t vramReadAddress, vramWriteAddress;

	uint8_t palette[32];
	uint8_t ntRam[0x800];
};

struct Pulse {
	uint8_t duty, dutyStep;
	bool lengthHalt, constant;
	uint8_t volume;
	uint8_t lengthCounter;
	uint16_t timerPeriod, timer;
	bool sweepEnabled, sweepNegate, sweepReload;
	uint8_t sweepPeriod, sweepShift, sweepCounter;
	bool envelopeStart;
	uint8_t envelopeDivider, envelopeDecay;
	bool second;
	bool enabled;
};

struct Triangle {
	bool control;
	uint8_t linearReload, linearCounter;
	bool linearReloadFlag;
	uint8_t lengthCounter;
	uint16_t timerPeriod, timer;
	uint8_t step;
	bool enabled;
};

struct Noise {
	bool lengthHalt, constant;
	uint8_t volume;
	uint8_t lengthCounter;
	bool mode;
	uint16_t timerPeriod, timer;
	uint16_t shift;
	bool envelopeStart;
	uint8_t envelopeDivider, envelopeDecay;
	bool enabled;
};

// The delta modulation channel. A get cycle is one DMA can read memory in, a put cycle one it can write
// in; the two alternate. The channel's timer runs on puts.
struct Dmc {
	// The output level, 0-127 ($4011), as the mixer takes it
	uint8_t output;
	// The level before a $4011 write in the cycle now running, if there was one: an output clock at the
	// cycle's end still starts from it
	uint8_t levelBefore;
	bool levelWritten;
	// $4010: the IRQ enable, the loop bit and the rate's index (0-15)
	bool irqEnabled, loop;
	uint8_t rate;
	// $4012 and $4013 as written
	uint8_t startRegister, lengthRegister;
	// $4015 bit 4, written or read: bytes of the sample are left to fetch
	bool active;
	// active as the last get cycle's start saw it, and as the get before that saw it. The second is what
	// lets the reader ask for bytes.
	bool activeSeen, reading;
	// The sample starts: address and bytesLeft are loaded at the next put
	bool startDue;
	// The buffer holds a byte the shifter hasn't taken
	bool full;
	uint8_t buffer;
	// A DMA put a byte in the buffer in the cycle now running; it's counted at the cycle's end
	bool fetched;
	// The next byte's address ($8000-$FFFF), and how many are left to fetch, that one too (up to 4081; 0
	// before the first start)
	uint16_t address, bytesLeft;
	// The output unit: the byte it plays, its next bit in bit 0; the output clocks since the last chance to
	// take one from the buffer (0-7); and whether that found the buffer empty, so it plays nothing
	uint8_t shifter, bitCount;
	bool silent;
	// The channel's IRQ flag ($4015 bit 7)
	bool irqFlag;
	// Put cycles to pass before the one with the next output clock (0-511)
	uint16_t timer;
};

// The frame counter ($4017)
struct FrameCounter {
	// APU cycles since the sequence began: even in gets, odd in puts; -1 in the put just before it begins
	int32_t clock;
	// APU cycles until a $4017 write restarts the sequence (1-3), 0 for no write waiting
	uint8_t restart;
	// $4017 bits 7 and 6
	bool fiveStep, inhibit;
	// fiveStep as the last get cycle's start saw it: which sequence the clock is in
	bool fiveStepSeen;
	// The IRQ flag, and $4015 bit 6, which the last get cycle's start took from it
	bool flag, flagSeen;
	// The program has written $4017 since power-on: until then the flag raises no IRQ
	bool written;
};

// A controller port's serial report on its way in
struct Port {
	// The CPU cycle (cpu.cycles) of the port's last read: reads in cycles in a row clock the controller once,
	// when they end
	uint64_t readCycle;
	// The controller's bits from the one it shows now, that one in bit 31
	uint32_t report;
	// What the port gave the last read, bits 0-4 (all eight on a VS. System)
	uint8_t bits;
	// The last read's clock hasn't shifted the report yet
	bool shiftOwed;
};

struct Apu {
	struct Pulse pulse[2];
	struct Triangle triangle;
	struct Noise noise;
	struct Dmc dmc;
	struct FrameCounter frame;
	struct Port port[2];
	// $4016 bit 0 as written, and the strobe pin, which follows it at the next put
	bool strobeWritten, strobe;
	// IRQ_FRAME and IRQ_DMC, for flags set at the start of the cycle now running: they reach the CPU's line
	// (cpu.irqLine) at its end
	uint8_t irqDue;
	// A channel (1 and 2 the pulses, 3 the triangle, 4 the noise, 0 for none) whose length counter or halt
	// was written in the get cycle now running, and both as they were before: a half frame at the cycle's
	// end still goes by those
	uint8_t lengthChannel, lengthBefore;
	bool haltBefore;
	// $4015 was written and no get cycle has started since, and the channels (bits 0-3) whose length
	// counters its zeros clear at the next put
	bool enablesWritten;
	uint8_t lengthClears;
	// APU cycles since the last power-on: the sound's time base, the cart's too
	uint64_t cycles;
	// The mix only changes when a channel's output can
	bool mixDirty;
	// The frontend's mixer is on (nes.mixer)
	bool stereo;
	// The mix's level as last noted for the sound, the left side's with the frontend's mixer
	int32_t lastMix;
};

// The DMA units. A whole DMA runs before the read it halted the CPU at, so between instructions there's
// only what was asked for.
struct Dma {
	// The CPU cycle (cpu.cycles) in which the last read a DMA had halted got through, 0 for none
	uint64_t heldCycle;
	// $4014 was written: a sprite DMA waits for the CPU's next read. And the page it copies, which stays
	// after it.
	bool spriteAsked;
	uint8_t spritePage;
};

// The voices of the carts' sound chips, each with its own volume and position in the frontend's mix
enum Voice {
	VOICE_VRC6_PULSE1, VOICE_VRC6_PULSE2, VOICE_VRC6_SAW,
	VOICE_VRC7_1, VOICE_VRC7_2, VOICE_VRC7_3, VOICE_VRC7_4, VOICE_VRC7_5, VOICE_VRC7_6,
	VOICE_5B_A, VOICE_5B_B, VOICE_5B_C,
	VOICE_N163_1, VOICE_N163_2, VOICE_N163_3, VOICE_N163_4, VOICE_N163_5, VOICE_N163_6, VOICE_N163_7, VOICE_N163_8,
	VOICE_MMC5_PULSE1, VOICE_MMC5_PULSE2, VOICE_MMC5_PCM,
	// An NSF's Disk System sound, which only Cart Sound Volume sets
	VOICE_FDS,
	VOICES
};
// Most voices a board has at once (an NSF with every chip)
enum { VOICES_MOST = 24 };

// A board: which parts of the cartridge the CPU and PPU see, and its registers.
struct Board {
	const char* name;
	void (*reset)(struct NES*, bool hard);
	// Writes to $4020-$FFFF, after any RAM page there has taken the value
	void (*write)(struct NES*, uint16_t address, uint8_t value);
	// Reads from pages set in readHooks (4 KB each)
	uint8_t (*read)(struct NES*, uint16_t address);
	// Whether those reads can depend on the PPU (its state, or an IRQ it drives), so the PPU is caught
	// up first and the IRQ's quiet stretch worked out again after; NULL for always
	bool (*readsFollowPpu)(struct NES*);
	// The same for writes: whether a write to address can change what the PPU fetches or the board's
	// IRQ, so the PPU is caught up first and the IRQ's quiet stretch worked out again after; NULL for
	// always (writes to the board's work RAM, its keyboard, its sound or its PRG banks needn't)
	bool (*writesFollowPpu)(struct NES*, uint16_t address, uint8_t value);
	// Writes to the PPU's registers ($2000-$3FFF), shown to a board that watches them (a CHR RAM lock
	// set by writes to $2007) with the PPU caught up, just before the PPU takes them; NULL for none
	void (*registerWrite)(struct NES*, uint16_t address, uint8_t value);
	// A one-chip NES's own registers in $2000-$3FFF (such as $2010-$201F, mirrored every $20): true for
	// those, which registerWrite and registerRead take and the PPU doesn't see; NULL for none
	bool (*ownsRegister)(struct NES*, uint16_t address);
	uint8_t (*registerRead)(struct NES*, uint16_t address);
	// $2000 bit 7 reads as set through the vertical blank, whatever $2002 has been read
	bool blankAt2000;
	// Writes to $4014 the board's own DMA takes (returning true) instead of the CPU's
	bool (*spriteDma)(struct NES*, uint8_t page);
	// Lines a board's own video timing has in vblank beyond the console's, run as an overclock's are
	int blankLines;
	// Writes to $4000-$401F a board without the 2A03 takes (returning true); NULL for none
	bool (*soundWrite)(struct NES*, uint16_t address, uint8_t value);
	// For a board watching every PPU address (not an MMC3's A12 filter) whose watch can't raise its IRQ:
	// whether whole tiles may show it their fetches, in step()'s order, instead of dot by dot
	bool (*tilesShowBus)(struct NES*);
	// Every PPU bus address the PPU puts out, for boards set to watch it; busA12 for those that only
	// act on A12 rising, so stretches with A12 low can go unwatched
	void (*ppuBus)(struct NES*, uint16_t address);
	bool busA12;
	// Whether the board ignores being shown again the address it was just shown (a watch that only
	// latches banks from the address), so a stretch where the bus holds still can show it once
	bool (*busRepeatsIgnored)(struct NES*);
	// With ppuReadHook set and watchPpuBus not: the board reads the PPU's fetches through ppuRead, and
	// while rendering is off is shown the bus (v, as the CPU moves it) as a watching board is
	bool busShownBlank;
	// OAM keeps sprite attribute bits 2-4, which a 2C02 doesn't store (the VT chips' extra pattern bank bits)
	bool oamAttributeBits;
	// Reads of the PPU's pattern and name tables, for boards that change data as it's fetched
	uint8_t (*ppuRead)(struct NES*, uint16_t address);
	void (*cpuCycle)(struct NES*);
	// Instead of cpuCycle, for a board that only matters when something looks: its CPU-clocked parts
	// run cycles at a time (cpuCycles), cpuQuiet() cycles can pass before its IRQ can change, and
	// audioSum() is its sound summed over APU cycles first..last (each level once, as it ran), and in
	// sides each side's sum for the frontend's mix
	void (*cpuCycles)(struct NES*, int cycles);
	int (*cpuQuiet)(struct NES*);
	int32_t (*audioSum)(struct NES*, uint64_t first, uint64_t last, float sides[2]);
	// M2 rising, partway through each CPU cycle
	void (*m2Rise)(struct NES*);
	// PPU dots during which the board's IRQ line can't change on its own
	int (*irqQuietDots)(struct NES*);
	// The start of each line, while rendering (and line 240 to end the frame)
	void (*scanline)(struct NES*, int line);
	// scanline on lines 0-240 with rendering off too
	bool scanlineBlank;
	// A handheld's LCD: its size and whether it shows the whole picture shrunk to it, or else the part
	// that size from the top left (width 0 for no LCD); NULL for none
	void (*screen)(struct NES*, int* width, int* height, bool* whole);
	// The board's own sound, mixed with the APU's
	int (*audio)(struct NES*);
	// The same, voice by voice (ids[i] an enum Voice, levels[i] its share, summing to audio()); the
	// count. For the frontend's mix of each voice's volume and position.
	int (*voices)(struct NES*, uint8_t* ids, int* levels);
	// Restore pointers from registers after a state load
	void (*sync)(struct NES*);
	// A state's board fields checked before any of the state is taken (nes is the state's machine, with
	// this run's board and cartridge): what picks from a table, shifts or counts brought into the range
	// the board keeps it in, no change for a state it saved itself; false for one it can't be in. extra
	// is the state's saveExtra bytes, NULL for a board without them.
	bool (*loaded)(struct NES*, const uint8_t* extra);
	size_t stateSize;
	// State kept outside boardState: written to out, or with out NULL only measured
	size_t (*saveExtra)(struct NES*, uint8_t* out);
	void (*loadExtra)(struct NES*, const uint8_t* in);
	// The board's own RAM the battery keeps, saved after the cartridge's (size bytes), or NULL
	uint8_t* (*batteryRam)(struct NES*, size_t* size);
	// A variant's description, for boards that share their code
	const void* data;
	// Writes to $4016, for boards wired to the controller port's OUT pins (the VS. System's)
	void (*out)(struct NES*, uint8_t value);
	// A pad's buttons with the lines the board pulls low among them, for boards wired to a built-in pad's
	// inputs; NULL for none
	uint8_t (*padLines)(struct NES*, int port, uint8_t pad);
	// A text LCD's line, for boards with one; NULL for none
	const char* (*text)(struct NES*);
	// The start of each frame, for cabinets that time play and count coins: true when the board pulls
	// the console's reset line. NULL for none.
	bool (*frame)(struct NES*);
};

struct Cart {
	RUN_POINTER(uint8_t* prg, prgSlot);
	uint32_t prgSize;
	RUN_POINTER(uint8_t* chr, chrSlot);
	uint32_t chrSize;
	bool chrRam;
	// CHR RAM beside CHR ROM, on boards that have both
	RUN_POINTER(uint8_t* vram, vramSlot);
	uint32_t vramSize;
	RUN_POINTER(uint8_t* wram, wramSlot);
	uint32_t wramSize;
	// The work RAM is a ported board's own buffer, which the board frees
	bool wramBorrowed;
	// NES 2.0's miscellaneous ROM, such as a protection chip's program
	RUN_POINTER(uint8_t* misc, miscSlot);
	uint32_t miscSize;
	// The jumper setting known for this dump, or -1
	int jumper;
	// Disk System sides, as the drive reads them (boards/fds.c)
	RUN_POINTER(uint8_t* disk, diskSlot);
	uint32_t diskSideSize;
	int diskSides;
	uint32_t batterySize;
	bool battery;
	// The header says there is work RAM: an NES 2.0 one gives its size, an older one only a battery
	bool wramStated;
	// A dump known to be made for emulators, whose header can't say so
	bool emulatorMade;
	int mapper, submapper;
	// An NES 2.0 header, or sizes and submapper from the list of fixed headers
	bool nes2;
	// A VS. System board, its PPU (NES 2.0's numbering: RP2C03 0-1, RP2C04-0001 to -0004 2-5,
	// RC2C03 6-7, RC2C05-01 to -05 8-12) and its protection (NES 2.0's hardware type)
	bool vs;
	uint8_t vsPpu, vsHardware;
	// A PlayChoice-10 game, on that cabinet's RGB PPU
	bool playchoice;
	enum Mirroring mirroring;
	enum Region region;
	uint32_t prgCrc;
	uint8_t header[16];
	uint8_t trainer[512];
	bool hasTrainer;
	uint8_t extraNt[0x800];
};

// The most cheat codes on at once: the largest public list for a game has about 1,800
enum { MAX_CHEATS = 8192 };

// Controller ports and the Famicom expansion port (input.c)
enum { DEVICE_PAD, DEVICE_ZAPPER, DEVICE_PADDLE, DEVICE_POWER_PAD, DEVICE_NONE, DEVICE_MOUSE, DEVICE_SUBOR_MOUSE, DEVICE_U_FORCE,
	DEVICE_RACERMATE, DEVICE_PIANO };
// The VT sets' own controls come in as expansions: wireless sensors, pinball, a mahjong panel, motion
// sensors on the chip's extra inputs
enum { EXPANSION_NONE, EXPANSION_HORI, EXPANSION_PADDLE, EXPANSION_MAT, EXPANSION_KEYBOARD, EXPANSION_VT_SENSOR,
	EXPANSION_VT_PINBALL, EXPANSION_VT_MAHJONG, EXPANSION_VT_MOTION, EXPANSION_VT_BUTTONS, EXPANSION_VT_SWITCHES,
	EXPANSION_VT_KEYPAD, EXPANSION_VT_DRAWING, EXPANSION_SUBOR_KEYBOARD, EXPANSION_HYPER_SHOT, EXPANSION_PUNCHING_BAG,
	EXPANSION_PARTY_TAP, EXPANSION_PACHINKO, EXPANSION_MAHJONG, EXPANSION_TABLET, EXPANSION_BIKE, EXPANSION_BARCODE };

// What the frontend plugged in and holds: players 3 and 4 (pads), the Zapper's aim (-1 off the
// screen), the paddle's button, the Power Pad's 12 buttons. The Famicom's other devices hold theirs in
// powerPad, as inputBits and inputLatch have them; the tablet's stylus is the Zapper's aim and trigger,
// its bar the paddle's button; the pachinko dial is the paddle's knob.
struct InputConfig {
	uint8_t device[2];
	bool fourScore;
	uint8_t expansion;
	uint8_t pads[2];
	bool mic;
	// Pads that report 0 after their 8 buttons, not 1
	bool padsEndLow;
	int16_t zapperX, zapperY;
	bool zapperTrigger;
	bool paddleButton;
	uint16_t powerPad;
	// The VS. System's DIP switches (1 in bit 0), coin slots and service button
	uint8_t vsDip;
	bool vsCoin[2], vsService;
};

// The devices' own state, with the paddle's knob (0-255)
struct InputState {
	uint32_t hori[2];
	uint16_t knob[2];
	uint8_t powerLow[2], powerHigh[2];
	uint8_t keyboardRow, paddle;
	bool keyboardColumn, keyboardEnable;
	uint8_t lastWrite;
	uint8_t vsCounter;
	// The VT pinball's plunger (reads into its low or high stretch, and whether high), or the mahjong
	// panel's row and the tile its controller marks. A drawing pad has its D-pad's hold and whether that
	// moved the pen last, and the pen's place in knob. A mouse picked by the header has whether it was used
	// last (vtCount).
	uint8_t vtCount, vtHigh;
};

struct Cheat {
	uint16_t address;
	uint8_t value;
	int16_t compare;
};

enum { MIX_PULSE1, MIX_PULSE2, MIX_TRIANGLE, MIX_NOISE, MIX_DMC, MIX_CART, MIX_CHANNELS };

struct NES {
	struct Cpu cpu;
	struct Ppu ppu;
	struct Apu apu;
	struct Dma dma;
	struct Cart cart;
	RUN_POINTER(const struct Board* board, boardSlot);
	uint8_t boardState[1024];

	uint8_t ram[0x800];
	enum Region region;
	// For a board with cpuCycles: the CPU cycles it hasn't run, and how many can pass before it must
	// (0xFFFF for other boards). In what was padding, so states keep their size; left out of them.
	uint16_t boardPending, boardQuiet;
	uint64_t masterClock;
	// Master clock phases: the CPU's (cpuPeriod long) and the PPU's (ppuPeriod long). The PPU runs
	// behind the CPU by ppuLag master clocks and catches up when something could observe it, with
	// ppuCpuClock the CPU's phase at the clock the PPU is on.
	int cpuClock, ppuClock, ppuCpuClock;
	int cpuPeriod, ppuPeriod;
	int ppuLag, ppuQuietTicks, mapperQuietTicks;
	// CPU cycles ahead known to be quiet with no interrupt about to change: ROM and RAM accesses
	// just count down, and the clocks catch up when the run ends (quietGranted is where it started)
	int quietBudget;
	// Something needs every CPU cycle stepped in full: exact timing, a board hook or the fast mode
	bool slowCycles;
	// A VT369's fast mode ($411C bit 7): the CPU at three times its clock (cpuPeriod 4), the APU and
	// the board's clock on the cycles where cpuThird is 0. In what was padding.
	bool cpuFast;
	uint8_t cpuThird;
	// APU cycles the CPU has passed but the APU hasn't run, and how many can pass before it must
	int apuPending, apuQuiet;
	bool ppuEveryCycle;
	// The frame won't be shown: the fast PPU leaves out what only the picture needs
	bool skipPixels;
	// For boards that only act on A12 changing: the A12 they were last shown, if busShown
	bool busShown, busA12Shown;
	int quietGranted;
	// The master clock of this CPU cycle's access, for boards that count M2 from the PPU's side, and
	// the next master clock the PPU hasn't run
	uint64_t slotTick, ppuTick;
	// Every master clock in order, as the reference for the catch-up (tests/selfdiff.c)
	bool exactTiming;
	// The half-dot PPU (ppu.c) instead of the fast one (ppu-fast.c)
	bool exactPpu;
	// The fast PPU dot by dot, its sprites found and fetched as the hardware does (PPU Accuracy: Balanced)
	bool dotPpu;
	// Which of the master clock's four ticks the PPU starts on when an NTSC console is switched on, the
	// frontend's setting: real ones start on any of them
	uint8_t powerClock;

	// $4020-$FFFF in 4 KB pages
	RUN_POINTER(uint8_t* prgPages[16], prgPagesSlot[16]);
	bool prgWritable[16];
	uint16_t readHooks;
	// A VT09 or later one-chip NES: 4 KB of CPU RAM, $0800-$0FFF kept after the work RAM's 8 KB. A VT369
	// reads its internal ROM at $1000-$1FFF, a copy kept 4 KB further on; a hotel box has 8 KB of RAM, its
	// $1000-$1FFF there too
	bool ram4k, internalRom, ram8k;
	// A board's frame signal on the NMI line at each vertical blank, whatever $2000 bit 7 says
	bool frameNmi;
	// A VT32's opcode key, and the one the next jump or BRK takes on
	uint8_t opcodeKey, nextKey;
	// $0000-$3FFF on the PPU bus in 1 KB pages
	RUN_POINTER(uint8_t* chrPages[16], chrPagesSlot[16]);
	bool chrWritable[16];
	bool watchPpuBus;
	bool ppuReadHook;

	// The Disk System's BIOS, set before loading a disk
	RUN_POINTER(const uint8_t* fdsBios, fdsBiosSlot);

	// Controllers: buttons pressed, bit 0 A to bit 7 Right
	uint8_t pads[2];
	// The 4 KB pages of $8000-$FFFF that cheats change reads of (the cheats are at the end)
	uint16_t cheatPages;
	// A keyboard, for the boards that have one: keys down by libretro key code (RETROK_*)
	uint8_t keys[64];
	// Solder pads or DIP switches on the cart: the frontend's setting (-1 for the cart's own), and
	// whether the game has looked at them
	int jumper;
	bool hasJumper;
	// Buttons beyond a pad's eight, for the plug-and-play sets that have them: bit 0 X, 1 Y, 2 L
	uint8_t extraButtons;
	// What console RAM holds at power-on (enum PowerRam), the frontend's setting: real RAM starts unknown
	uint8_t powerRam;
	// The output filters after the APU (enum ConsoleSound), the frontend's setting
	uint8_t consoleSound;

	// Options that leave the hardware behind. Overclocking adds overclockLines lines each frame, in
	// vblank or after the picture (overclockPostRender): the PPU repeats an idle line that many times
	// (overclockRepeat left, overclockHolding while it does) while the APU and the board's CPU clock
	// stand still for the same time (overclockTicks left). noSpriteLimit draws more than 8 sprites a
	// line.
	int overclockLines;
	bool overclockPostRender;
	int overclockTicks, overclockRepeat;
	bool overclockHolding;
	bool noSpriteLimit;
	// Emulators' rules rather than a cartridge's, for games made to run on those (enum EmulatorRules), the
	// frontend's setting
	uint8_t emulatorRules;
	// The Disk System's sides are the player's to change, as on the console; otherwise the drive changes
	// them itself. The frontend's setting.
	bool diskByHand;

	RUN_POINTER(uint16_t* frameBuffer, frameBufferSlot);
	bool frameDone;

	// Audio: samples at the CPU's rate are filtered down to sampleRate
	RUN_POINTER(int16_t* audioOut, audioOutSlot);
	uint64_t audioCount, audioCapacity;
	int sampleRate;
	int64_t audioPhase;
	int32_t audioAccum, audioAccumCount;
	// The mix's level from audioCycle on, and where it changes after that, in APU cycles; turned into
	// samples by apuFlushAudio()
	uint64_t audioCycle;
	int32_t audioLevel;
	uint32_t audioChangeCount;
	struct AudioChange {
		uint64_t cycle;
		int32_t level, right;
	} audioChanges[8192];
	int32_t hpPrev, hpOut, lpOut;

	// Cheats from the frontend: how many of cheat.c's codes are on. (The codes were once here: their room
	// stays, for the save states' layout)
	uint8_t cheatsWereHere[768];
	int cheatCount;
	struct InputConfig input;
	struct InputState inputState;

	// The frontend's mixer: each channel's left and right gain (pulse 1, pulse 2, triangle, noise,
	// DMC, the cart's sound); off, the console's mono mix
	struct Mixer {
		bool custom;
		float gain[MIX_CHANNELS][2];
		// The right side's mix, sample sum, level and filters
		int32_t lastRight, accumRight, levelRight;
		int32_t hpPrev, hpOut, lpOut;
	} mixer;

	// A VS. DualSystem: the other board, the 2 KB both reach at $6000-$7FFF, whether this board can
	// reach it now, and whether this is the second board
	RUN_POINTER(struct NES* dual, dualSlot);
	RUN_POINTER(uint8_t* vsShared, vsSharedSlot);
	bool vsSub, vsRamAccess;
};

// cart.c
bool cartLoad(struct NES*, const uint8_t* data, size_t size);
void cartFree(struct NES*);

// nes.c
// Console RAM at power-on: $00 but for one $FF in every 256 bytes; all $FF; runs of two $00 bytes and
// two $FF; all $00
enum PowerRam { POWER_RAM_MOSTLY_00, POWER_RAM_FF, POWER_RAM_RUNS, POWER_RAM_00 };
// Emulators' rules for the dumps known to need them; never; always
enum EmulatorRules { EMULATOR_RULES_AUTO, EMULATOR_RULES_OFF, EMULATOR_RULES_ON };
bool nesEmulatorRules(const struct NES*);
// The output filters: the NES's 90 Hz high-pass and 14 kHz low-pass, or the Famicom's 37 Hz high-pass
enum ConsoleSound { CONSOLE_SOUND_NES, CONSOLE_SOUND_FAMICOM };

void nesInit(struct NES*);
bool nesLoad(struct NES*, const uint8_t* data, size_t size);
void nesReset(struct NES*, bool hard);
void nesRunFrame(struct NES*);
bool nesLoadDual(struct NES*, struct NES* sub, uint8_t* shared, const uint8_t* data, size_t size);
void nesRunFrameDual(struct NES*, uint16_t* subPicture);
void nesResetDual(struct NES*, bool hard);
void nesFree(struct NES*);
void nesSetRegion(struct NES*, enum Region);
void nesSetCpuFast(struct NES*, bool fast);

// state.c
// A loaded state's bools, as where each lies and how many in a row: read as bytes and made 0 or 1, as
// a crafted state's 2 to 255 isn't a bool (stateBools)
struct StateBool {
	uint32_t at, count;
};
#define STATE_BOOL(type, field) { offsetof(type, field), sizeof(((type*) 0)->field) }
static inline void stateBools(void* state, const struct StateBool* bools, size_t count) {
	_Static_assert(sizeof(bool) == 1, "a bool is a byte");
	uint8_t* b = state;
	for (size_t i = 0; i < count; i++) {
		for (uint32_t n = 0; n < bools[i].count; n++) {
			b[bools[i].at + n] = b[bools[i].at + n] != 0;
		}
	}
}
// A state starts with these, the size of struct NES and the PRG's CRC, four bytes each
enum { STATE_MAGIC = 0x53454E41, STATE_VERSION = 2 };
size_t nesStateSize(const struct NES*);
// A version 1 state (arqNES 1.0 to 1.8) made into one of today's version, for the caller to check, load and
// free, with its new size; NULL for any other. A DualSystem's two go in one block, as the core saves them.
uint8_t* nesStateUpgrade(const struct NES*, const void* data, size_t* size);
// Whether a state would load, with nothing of it taken
bool nesStateCheck(struct NES*, const void* data, size_t size);
bool nesSaveState(struct NES*, void* data, size_t size);
bool nesLoadState(struct NES*, const void* data, size_t size);
// A DualSystem's two boards' states, one after the other (first and second bytes): both or neither
bool nesLoadStateDual(struct NES*, struct NES* sub, const void* data, size_t first, size_t second);
void nesSetMirroring(struct NES*, enum Mirroring);
void nesSetNametable(struct NES*, int index, uint8_t* page);
// Banks in units of size bytes, counted from the start of PRG ROM, CHR (ROM or RAM) or work RAM
void nesMapPrg(struct NES*, uint16_t address, uint32_t size, int bank);
void nesMapWram(struct NES*, uint16_t address, uint32_t size, int bank, bool writable);
void nesUnmapPrg(struct NES*, uint16_t address, uint32_t size);
void nesMapChr(struct NES*, uint16_t address, uint32_t size, int bank);
void nesMapVram(struct NES*, uint16_t address, uint32_t size, int bank);
void nesSetIrq(struct NES*, int source, bool on);

// The extra lines: the overclock option's, and a board's own, which go in vblank and take the option's along
static inline int nesExtraLines(const struct NES* nes) {
	return nes->overclockLines + nes->board->blankLines;
}

static inline bool nesExtraPostRender(const struct NES* nes) {
	return nes->overclockPostRender && !nes->board->blankLines;
}

// Where an overclocked frame's extra lines start. Their time is rounded to a whole number of the APU's
// clocks, two CPU cycles each, so that the CPU comes out of it on the half it went in on.
static inline void nesOverclockPoint(struct NES* nes, bool postRender) {
	int const lines = nesExtraLines(nes);
	if (lines && nesExtraPostRender(nes) == postRender && !nes->overclockHolding) {
		int const clock = 2 * nes->cpuPeriod * (nes->cpuFast ? 3 : 1);
		nes->overclockTicks = (lines * 341 * nes->ppuPeriod + clock / 2) / clock * clock;
		nes->overclockRepeat = lines;
	}
}

// At the end of a line: whether the PPU goes through it again rather than on to the next
static inline bool nesOverclockHold(struct NES* nes, int line) {
	nes->overclockHolding = nes->overclockRepeat && line == (nesExtraPostRender(nes) ? 240 : 242);
	if (nes->overclockHolding) {
		nes->overclockRepeat--;
	}
	return nes->overclockHolding;
}

// input.c
uint32_t inputReport(struct NES*, int port);
void inputLatch(struct NES*);
// The CPU's clock in Hz (apu.c)
int clockRateOf(const struct NES*);
uint8_t inputBits(struct NES*, int port);
// The CPU RAM byte at address ($0000-$1FFF)
static inline uint8_t* nesRam(struct NES* nes, uint16_t address) {
	if (nes->ram4k) {
		if ((nes->internalRom || nes->ram8k) && (address & 0x1000)) {
			return &nes->cart.wram[0x3000 | (address & 0xFFF)];
		}
		if (address & 0x0800) {
			return &nes->cart.wram[0x2000 | (address & 0x7FF)];
		}
	}
	return &nes->ram[address & 0x7FF];
}
// Bits MAME leaves to chance on the VT sets' controls, from the cycle count so a state replays them
uint8_t inputNoise(struct NES*);
// The VT chips' extra input pins: 0-7 at $410E (port 0), 8-15 at $410F
uint8_t inputExtraPins(struct NES*, int port);
uint8_t vsProtectionRead(struct NES*, uint16_t address);
void inputWrite(struct NES*, uint8_t value);

// The devices that keep more than InputState has room for keep it in NES.keys, which is a keyboard's
// otherwise: one with these is never plugged in with a keyboard.
struct UForce {
	uint32_t scanned, strobed; // CPU cycles
	// How near a hand is to each sensor, 0-30, in the order they're reported; Start and Select in bits 0-1
	uint8_t sensors[8], buttons;
	uint8_t step;
};
struct Racermate {
	uint32_t clocked;
	uint16_t speed, power; // 1/50 mph, and 3/4 W
	uint8_t pulse, buttons;
	uint8_t count, half, index, packet[3];
};
struct BarcodeBattler {
	uint32_t start;
	uint8_t text[20];
	uint8_t sending;
};
enum { PIANO_KEYS = 49, PIANO_LOWEST = 36 };
struct Piano {
	uint32_t strobed;
	uint8_t mode, bits, data, matched;
	uint8_t first, count, pedal, panel;
	uint8_t held[7];
	uint8_t queue[32];
};
#define INPUT_STORE(nes, type) ((struct type*) (void*) (nes)->keys)
bool inputUsesStore(const struct NES*);
// The digits of an EAN-13 or EAN-8 barcode, its check digit added if it's left out; 0 if it's neither
int barcodeDigits(const char* text, uint8_t digits[13]);
bool barcodeSend(struct NES*, const char* text);
// The piano's keys by velocity (0 up), its pedal and the 8 buttons on its panel; and the MIDI bytes the
// game has sent it since the last call
void pianoPlay(struct NES*, const uint8_t velocity[PIANO_KEYS], bool pedal, uint8_t panel);
int pianoSent(const uint8_t** bytes);

// input.c: the RGB PPUs' colors (vs-palettes.inc)
extern const uint16_t vsPalettes[5][64];

// cheat.c
void nesCheatClear(struct NES*);
bool nesCheatAdd(struct NES*, const char* codes);
// One code (a Game Genie code, or AAAA:VV or AAAA?CC:VV) of length characters; false if it isn't one
bool nesCheatParse(const char* code, size_t length, struct Cheat* cheat);
uint8_t nesCheatRead(const struct NES*, uint16_t address, uint8_t value);
void nesCheatFrame(struct NES*);

// cpu.c
void nesTick(struct NES*);
void nesPpuSync(struct NES*);
void nesApuSync(struct NES*);
// The frontend's volume and position for each voice (enum Voice): each side's gain; custom says some
// differ from full volume in the middle
void apuSetVoiceGains(const float gains[VOICES][2], bool custom);
// Runs a board's cpuCycles through the cycles the CPU has passed
void nesBoardSync(struct NES*);
// For a write that may change when a batched board's IRQ comes: the board up to now, its quiet stretch
// worked out again after the write. Nothing for a board without cpuCycles, whose quiet count stays
// open (boards share write handlers).
static inline void nesBoardWriteSync(struct NES* nes) {
	if (nes->board->cpuCycles) {
		nesBoardSync(nes);
		nes->boardQuiet = 0;
	}
}
// A board's sound for Board.audioSum, as runs of APU cycles at one level: cartLevelsStart() before it
// runs the cycles it's been given (the last of them the APU's count), cartLevelsPut() each run's level
// and length in order, cartLevelsSum() for audioSum. One board's at a time; not in the state, as the
// mix takes them all by the end of each frame.
void cartLevelsStart(struct NES*, int cycles);
void cartLevelsPut(struct NES*, int32_t level, int cycles);
int32_t cartLevelsSum(uint64_t first, uint64_t last, float sides[2]);
// CPU cycles between the DMC's output clocks at the rate $4010 set
int nesDmcPeriod(const struct NES*);
void nesPpuSyncAhead(struct NES*, int clocks);
void cpuReset(struct NES*, bool hard);
void cpuStep(struct NES*);
void cpuRun(struct NES*);
// Brings the clocks up to the quiet cycles cpuStep() has run without counting them
void cpuSettle(struct NES*);
uint8_t cpuPeek(struct NES*, uint16_t address);

// bus.c
uint8_t busRead(struct NES*, uint16_t address);
void busWrite(struct NES*, uint16_t address, uint8_t value);

// Picture layers left out of the picture the frontend gets (Layer Toggles): only what's drawn changes,
// so the game sees them all (sprite 0 still hits) and states and netplay don't depend on them
enum { LAYER_BACKGROUND = 1, LAYER_SPRITES_FRONT = 2, LAYER_SPRITES_BEHIND = 4 };
extern uint8_t nesHiddenLayers;

// ppu.c
void ppuReset(struct NES*, bool hard);
void ppuStep(struct NES*);
void ppuHalfStep(struct NES*);
uint8_t ppuReadRegister(struct NES*, uint16_t address);
// Whether the PPU, as caught up, is on one of the vertical blank's lines
bool ppuBlanking(const struct NES*);
void ppuWriteRegister(struct NES*, uint16_t address, uint8_t value, uint8_t busBefore);
bool ppuNmiOutput(const struct NES*);
int ppuQuietDots(const struct NES*);
// Whether a $2007 access is still going through the exact PPU's latches, on its way to moving v
static inline bool ppuDataLatched(const struct Ppu* ppu) {
	return ppu->rdSR | ppu->rdL[0] | ppu->rdL[2] | ppu->rdL[4] | ppu->wrSR | ppu->wrL[0] | ppu->wrL[2] | ppu->wrL[4];
}

// ppu-fast.c
void fastRun(struct NES*, int dots);
uint8_t fastReadRegister(struct NES*, uint16_t address);
bool fastStatusAhead(struct NES*, uint8_t* out);
int ppuHitHorizon(const struct NES*);
void ppuCopyOamRow(struct NES*);
bool fastOamWriteAhead(struct NES*, uint8_t value);
void fastWriteRegister(struct NES*, uint16_t address, uint8_t value, uint8_t busBefore);
uint8_t ppuBusRead(struct NES*, uint16_t address);

// apu.c
void apuReset(struct NES*, bool hard);
// A loaded state's APU, its bools and region already checked, brought into the range the APU keeps it in
void apuChecked(struct NES*);
void apuCycle(struct NES*);
void apuRun(struct NES*, int cycles);
int apuQuietCycles(struct NES*);
void apuFlushAudio(struct NES*);
void apuSettleAudio(struct NES*);
void apuWrite(struct NES*, uint16_t address, uint8_t value);
uint8_t apuBusRead(struct NES*, uint8_t value, uint16_t address, bool driven);

// boards.c
const struct Board* boardFind(const struct Cart*);

#endif
