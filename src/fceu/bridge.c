/* Copyright (c) 2026 Magnominus
 * The mapping functions are FCEUmm's cart.c (Copyright (C) 2002 Xodnizel), under the GNU General
 * Public License, version 2 or later.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"

#include <stdlib.h>

#include "fceu-types.h"
#include "fceu.h"
#include "cart.h"
#include "ppu.h"
#include "x6502.h"
#include "state.h"
#include "fceu-memory.h"
#include "sound.h"
#include "git.h"
#include "ines.h"
#include "unif.h"
#include "fds_apu.h"

// FCEUmm's board files on arqNES, for the mappers arqNES has no board of its own for. They bank into
// FCEUmm's Page and VPage tables, which are copied into the NES's page tables after each call into
// a board. Their state is FCEUmm's globals, so there is one of these at a time.

static struct NES* nes;
static CartInfo info;
// dirty: the PRG pages (and the rest) to copy again; chrDirty: only the CHR and name table pages
static bool loaded, dirty, chrDirty, handlersDirty;
static uint16_t handlerPages;

uint8_t* fceuRam;
uint8_t* fceuNtaram;
X6502 X;
uint32_t timestamp, sound_timestamp, soundtsoffs;
uint64_t timestampbase;
int scanline;
uint32_t RefreshAddr;
uint8_t PPU[4];
uint8_t PAL;
unsigned dendy;
int MMC5Hack, PEC586Hack;
void (*GameHBIRQHook)(void), (*GameHBIRQHook2)(void);
void FP_FASTAPASS(1) (*PPU_hook)(uint32_t A);
void FP_FASTAPASS(1) (*MapIRQHook)(int a);
void (*GameStateRestore)(int version);
static FCEUGI gameInfo;
FCEUGI* GameInfo = &gameInfo;
uint8_t* vnapage[4];
uint8_t PPUNTARAM, PPUCHRRAM;
readfunc ARead[0x10000];
writefunc BWrite[0x10000];
uint8_t *ROM, *VROM, *UNIFchrrama, *trainerpoo, *MiscROM;
uint32_t ROM_size, VROM_size;
EXPSOUND GameExpSound;
iNES_HEADER head;

void FCEUPPU_LineUpdate(void) {
	chrDirty = true;
}

// From FCEUmm's cart.c

uint8_t *Page[32], *VPage[8];
uint8_t **VPageR = VPage;
uint8_t *MMC5SPRVPage[8];
uint8_t *MMC5BGVPage[8];

static uint8_t PRGIsRAM[32];

static int CHRram[32];
static int PRGram[32];

uint8_t *PRGptr[32];
uint8_t *CHRptr[32];

uint32_t PRGsize[32];
uint32_t CHRsize[32];

uint32_t PRGmask2[32];
uint32_t PRGmask4[32];
uint32_t PRGmask8[32];
uint32_t PRGmask16[32];
uint32_t PRGmask32[32];

uint32_t CHRmask1[32];
uint32_t CHRmask2[32];
uint32_t CHRmask4[32];
uint32_t CHRmask8[32];

static INLINE void setpageptr(int s, uint32_t A, uint8_t *p, int ram) {
	uint32_t AB = A >> 11;
	int x;

	/* arqNES: only a change needs the pages copied again (boards set their banks again on every
	 * PPU_hook call) */
	if (p)
		for (x = (s >> 1) - 1; x >= 0; x--) {
			if (PRGIsRAM[AB + x] != ram || Page[AB + x] != p - A)
				dirty = true;
			PRGIsRAM[AB + x] = ram;
			Page[AB + x] = p - A;
		}
	else
		for (x = (s >> 1) - 1; x >= 0; x--) {
			if (PRGIsRAM[AB + x] || Page[AB + x])
				dirty = true;
			PRGIsRAM[AB + x] = 0;
			Page[AB + x] = 0;
		}
}

static uint8_t nothing[8192];
void ResetCartMapping(void) {
	int x;

	for (x = 0; x < 32; x++) {
		Page[x] = nothing - x * 2048;
		PRGptr[x] = CHRptr[x] = 0;
		PRGsize[x] = CHRsize[x] = 0;
	}
	for (x = 0; x < 8; x++) {
		MMC5SPRVPage[x] = MMC5BGVPage[x] = VPageR[x] = nothing - 0x400 * x;
	}
}

void SetupCartPRGMapping(int chip, uint8_t *p, uint32_t size, int ram) {
	PRGptr[chip] = p;
	PRGsize[chip] = size;

	PRGmask2[chip] = (size >> 11) - 1;
	PRGmask4[chip] = (size >> 12) - 1;
	PRGmask8[chip] = (size >> 13) - 1;
	PRGmask16[chip] = (size >> 14) - 1;
	PRGmask32[chip] = (size >> 15) - 1;

	PRGram[chip] = ram ? 1 : 0;
}

void SetupCartCHRMapping(int chip, uint8_t *p, uint32_t size, int ram) {
	CHRptr[chip] = p;
	CHRsize[chip] = size;

	CHRmask1[chip] = (size >> 10) - 1;
	CHRmask2[chip] = (size >> 11) - 1;
	CHRmask4[chip] = (size >> 12) - 1;
	CHRmask8[chip] = (size >> 13) - 1;

	CHRram[chip] = ram;
}

DECLFR(CartBR) {
	return Page[A >> 11][A];
}

DECLFW(CartBW) {
	if (PRGIsRAM[A >> 11] && Page[A >> 11])
		Page[A >> 11][A] = V;
}

DECLFR(CartBROB) {
	if (!Page[A >> 11])
		return(X.DB);
	else
		return Page[A >> 11][A];
}

void FASTAPASS(3) setprg2r(int r, uint32_t A, uint32_t V) {
	if (!PRGptr[r] || PRGsize[r] < 2048) {
		setpageptr(2, A, NULL, PRGram[r]);
		return;
	}
	V &= PRGmask2[r];
	setpageptr(2, A, &PRGptr[r][V << 11], PRGram[r]);
}

void FASTAPASS(2) setprg2(uint32_t A, uint32_t V) {
	setprg2r(0, A, V);
}

void FASTAPASS(3) setprg4r(int r, uint32_t A, uint32_t V) {
	if (!PRGptr[r] || PRGsize[r] < 4096) {
		if (PRGptr[r] && PRGsize[r] >= 2048) {
			uint32_t mask2 = PRGmask2[r];
			uint32_t VA = V << 1;
			int x;
			for (x = 0; x < 2; x++)
				setpageptr(2, A + (x << 11), &PRGptr[r][((VA + x) & mask2) << 11], PRGram[r]);
		} else {
			setpageptr(2, A,            NULL, PRGram[r]);
			setpageptr(2, A + 0x800,    NULL, PRGram[r]);
		}
		return;
	}
	V &= PRGmask4[r];
	setpageptr(4, A, &PRGptr[r][V << 12], PRGram[r]);
}

void FASTAPASS(2) setprg4(uint32_t A, uint32_t V) {
	setprg4r(0, A, V);
}

void FASTAPASS(3) setprg8r(int r, uint32_t A, uint32_t V) {
	if (PRGsize[r] >= 8192) {
		V &= PRGmask8[r];
		setpageptr(8, A, PRGptr[r] ? (&PRGptr[r][V << 13]) : 0, PRGram[r]);
	} else {
		uint32_t VA = V << 2;
		int x;
		for (x = 0; x < 4; x++)
			setpageptr(2, A + (x << 11), PRGptr[r] ? (&PRGptr[r][((VA + x) & PRGmask2[r]) << 11]) : 0, PRGram[r]);
	}
}

void FASTAPASS(2) setprg8(uint32_t A, uint32_t V) {
	setprg8r(0, A, V);
}

void FASTAPASS(3) setprg16r(int r, uint32_t A, uint32_t V) {
	if (PRGsize[r] >= 16384) {
		V &= PRGmask16[r];
		setpageptr(16, A, PRGptr[r] ? (&PRGptr[r][V << 14]) : 0, PRGram[r]);
	} else {
		uint32_t VA = V << 3;
		int x;

		for (x = 0; x < 8; x++)
			setpageptr(2, A + (x << 11), PRGptr[r] ? (&PRGptr[r][((VA + x) & PRGmask2[r]) << 11]) : 0, PRGram[r]);
	}
}

void FASTAPASS(2) setprg16(uint32_t A, uint32_t V) {
	setprg16r(0, A, V);
}

void FASTAPASS(3) setprg32r(int r, uint32_t A, uint32_t V) {
	if (PRGsize[r] >= 32768) {
		V &= PRGmask32[r];
		setpageptr(32, A, PRGptr[r] ? (&PRGptr[r][V << 15]) : 0, PRGram[r]);
	} else {
		uint32_t VA = V << 4;
		int x;

		for (x = 0; x < 16; x++)
			setpageptr(2, A + (x << 11), PRGptr[r] ? (&PRGptr[r][((VA + x) & PRGmask2[r]) << 11]) : 0, PRGram[r]);
	}
}

void FASTAPASS(2) setprg32(uint32_t A, uint32_t V) {
	setprg32r(0, A, V);
}

void FASTAPASS(3) setchr1r(int r, uint32_t A, uint32_t V) {
	if (!CHRptr[r]) return;
	if (CHRsize[r] < 1024) return;
	FCEUPPU_LineUpdate();
	V &= CHRmask1[r];
	if (CHRram[r])
		PPUCHRRAM |= (1 << (A >> 10));
	else
		PPUCHRRAM &= ~(1 << (A >> 10));
	VPageR[(A) >> 10] = &CHRptr[r][(V) << 10] - (A);
}

void FASTAPASS(3) setchr2r(int r, uint32_t A, uint32_t V) {
	if (!CHRptr[r]) return;
	if (CHRsize[r] < 2048) return;
	FCEUPPU_LineUpdate();
	V &= CHRmask2[r];
	VPageR[(A) >> 10] = VPageR[((A) >> 10) + 1] = &CHRptr[r][(V) << 11] - (A);
	if (CHRram[r])
		PPUCHRRAM |= (3 << (A >> 10));
	else
		PPUCHRRAM &= ~(3 << (A >> 10));
}

void FASTAPASS(3) setchr4r(int r, uint32_t A, uint32_t V) {
	if (!CHRptr[r]) return;
	if (CHRsize[r] < 4096) return;
	FCEUPPU_LineUpdate();
	V &= CHRmask4[r];
	VPageR[(A) >> 10] = VPageR[((A) >> 10) + 1] =
							VPageR[((A) >> 10) + 2] = VPageR[((A) >> 10) + 3] = &CHRptr[r][(V) << 12] - (A);
	if (CHRram[r])
		PPUCHRRAM |= (15 << (A >> 10));
	else
		PPUCHRRAM &= ~(15 << (A >> 10));
}

void FASTAPASS(2) setchr8r(int r, uint32_t V) {
	int x;

	if (!CHRptr[r]) return;
	FCEUPPU_LineUpdate();
	if (CHRsize[r] < 8192) {
		V = 0;
	} else {
		V &= CHRmask8[r];
	}
	for (x = 7; x >= 0; x--)
		VPageR[x] = &CHRptr[r][V << 13];
	if (CHRram[r])
		PPUCHRRAM |= (255);
	else
		PPUCHRRAM = 0;
}

void FASTAPASS(2) setchr1(uint32_t A, uint32_t V) {
	setchr1r(0, A, V);
}

void FASTAPASS(2) setchr2(uint32_t A, uint32_t V) {
	setchr2r(0, A, V);
}

void FASTAPASS(2) setchr4(uint32_t A, uint32_t V) {
	setchr4r(0, A, V);
}

void FASTAPASS(1) setchr8(uint32_t V) {
	setchr8r(0, V);
}

void FASTAPASS(3) setntamem(uint8_t * p, int ram, uint32_t b) {
	FCEUPPU_LineUpdate();
	vnapage[b] = p;
	PPUNTARAM &= ~(1 << b);
	if (ram)
		PPUNTARAM |= 1 << b;
}

static int mirrorhard = 0;
void setmirrorw(int a, int b, int c, int d) {
	FCEUPPU_LineUpdate();
	vnapage[0] = NTARAM + a * 0x400;
	vnapage[1] = NTARAM + b * 0x400;
	vnapage[2] = NTARAM + c * 0x400;
	vnapage[3] = NTARAM + d * 0x400;
}

void FASTAPASS(1) setmirror(int t) {
	FCEUPPU_LineUpdate();
	if (!mirrorhard) {
		switch (t) {
		case MI_H:
			vnapage[0] = vnapage[1] = NTARAM; vnapage[2] = vnapage[3] = NTARAM + 0x400;
			break;
		case MI_V:
			vnapage[0] = vnapage[2] = NTARAM; vnapage[1] = vnapage[3] = NTARAM + 0x400;
			break;
		case MI_0:
			vnapage[0] = vnapage[1] = vnapage[2] = vnapage[3] = NTARAM;
			break;
		case MI_1:
			vnapage[0] = vnapage[1] = vnapage[2] = vnapage[3] = NTARAM + 0x400;
			break;
		}
		PPUNTARAM = 0xF;
	}
}

void SetupCartMirroring(int m, int hard, uint8_t *extra) {
	if (m < 4) {
		mirrorhard = 0;
		setmirror(m);
	} else {
		vnapage[0] = NTARAM;
		vnapage[1] = NTARAM + 0x400;
		vnapage[2] = extra;
		vnapage[3] = extra + 0x400;
		PPUNTARAM = 0xF;
	}
	mirrorhard = hard;
}

// The rest of FCEUmm's core that boards call

static DECLFW(BNull) {
}

static DECLFR(ANull) {
	return X.DB;
}

static DECLFR(ARAM) {
	return RAM[A & 0x7FF];
}

static DECLFW(BRAM) {
	RAM[A & 0x7FF] = V;
}

readfunc FASTAPASS(1) GetReadHandler(int32_t a) {
	return ARead[a];
}

writefunc FASTAPASS(1) GetWriteHandler(int32_t a) {
	return BWrite[a];
}

void FASTAPASS(3) SetReadHandler(int32_t start, int32_t end, readfunc func) {
	if (!func) {
		func = ANull;
	}
	for (int32_t x = start; x <= end; x++) {
		ARead[x] = func;
	}
	for (int32_t p = start >> 12; p <= end >> 12; p++) {
		handlerPages |= 1 << p;
	}
	handlersDirty = dirty = true;
}

void FASTAPASS(3) SetWriteHandler(int32_t start, int32_t end, writefunc func) {
	if (!func) {
		func = BNull;
	}
	for (int32_t x = start; x <= end; x++) {
		BWrite[x] = func;
	}
}

void FASTAPASS(1) X6502_IRQBegin(int w) {
	X.IRQlow |= w;
	nesSetIrq(nes, IRQ_MAPPER, true);
}

void FASTAPASS(1) X6502_IRQEnd(int w) {
	X.IRQlow &= ~w;
	nesSetIrq(nes, IRQ_MAPPER, X.IRQlow & (FCEU_IQEXT | FCEU_IQEXT2));
}

uint8_t FASTAPASS(1) X6502_DMR(uint32_t A) {
	return A < 0x2000 ? RAM[A & 0x7FF] : ARead[A](A);
}

void FASTAPASS(2) X6502_DMW(uint32_t A, uint8_t V) {
	if (A < 0x2000) {
		RAM[A & 0x7FF] = V;
	} else {
		BWrite[A](A, V);
	}
}

void* FCEU_gmalloc(uint32_t size) {
	return calloc(1, size);
}

void* FCEU_malloc(uint32_t size) {
	return calloc(1, size);
}

void FCEU_gfree(void* ptr) {
	free(ptr);
}

void FCEU_free(void* ptr) {
	FCEU_gfree(ptr);
}

void FCEU_printf(const char* format, ...) {
}

void FCEU_PrintError(const char* format, ...) {
}

void FCEU_CheatAddRAM(int s, uint32_t A, uint8_t* p) {
}

// Boards ask for their jumper as they power on
uint8_t FCEU_Jumper(void) {
	nes->hasJumper = true;
	return jumperSetting(nes);
}

void FCEU_MemoryRand(uint8_t* ptr, uint32_t size) {
	memset(ptr, 0, size);
}

void FCEU_MemoryRand_Reseed(uint32_t seed) {
}

uint32_t uppow2(uint32_t n) {
	uint32_t p = 1;
	while (p < n) {
		p <<= 1;
	}
	return p;
}

// FDS sound on the boards that carry it isn't played yet
void FDSSoundPower(void) {
}

void FDSSoundReset(void) {
}

DECLFW(FDSSoundWrite) {
}

// Save states: FCEUmm's state list, as one block

static struct {
	void* v;
	uint32_t s;
} exState[256];
static int exCount;
// Where the board's own begin, after what the cartridge holds
static int exBoard;

void ResetExState(void (*PreSave)(void), void (*PostSave)(void)) {
	exCount = 0;
}

void AddExState(void* v, uint32_t s, int type, char* desc) {
	if (!v || exCount == 256) {
		return;
	}
	if (s == ~0u) {
		for (SFORMAT* f = v; f->v; f++) {
			AddExState(f->v, f->s, 0, NULL);
		}
		return;
	}
	exState[exCount].v = v;
	exState[exCount].s = s & FCEUSTATE_SIZE_MASK;
	exCount++;
}

// FCEUmm's banks aren't in its state, and a board's restore doesn't always set them as they were,
// so the state keeps each page as the chip it's in and where: PRG pages, CHR pages, name tables
enum { PAGE_UNKNOWN, PAGE_NULL, PAGE_NOTHING, PAGE_NT, PAGE_PRG = 8, PAGE_CHR = PAGE_PRG + 32 };
#define PAGE_COUNT (32 + 8 + 4)

static void pageTag(const uint8_t* p, uint32_t* tag) {
	tag[0] = PAGE_UNKNOWN;
	tag[1] = 0;
	if (!p) {
		tag[0] = PAGE_NULL;
	} else if (p >= nothing && p < nothing + sizeof(nothing)) {
		tag[0] = PAGE_NOTHING;
		tag[1] = (uint32_t) (p - nothing);
	} else if (p >= NTARAM && p < NTARAM + 0x800) {
		tag[0] = PAGE_NT;
		tag[1] = (uint32_t) (p - NTARAM);
	} else {
		for (int c = 0; c < 32; c++) {
			if (PRGptr[c] && p >= PRGptr[c] && p < PRGptr[c] + PRGsize[c]) {
				tag[0] = PAGE_PRG + c;
				tag[1] = (uint32_t) (p - PRGptr[c]);
				return;
			}
			if (CHRptr[c] && p >= CHRptr[c] && p < CHRptr[c] + CHRsize[c]) {
				tag[0] = PAGE_CHR + c;
				tag[1] = (uint32_t) (p - CHRptr[c]);
				return;
			}
		}
	}
}

// A tag as a pointer, false for one this build can't name or that isn't a whole page (size bytes, the
// CPU's 2 KB or the PPU's 1 KB) of its chip there, which leaves the page as the run has it
static bool pageFrom(const uint32_t* tag, uint32_t size, uint8_t** p) {
	uint8_t* base = NULL;
	uint32_t length = 0;
	if (tag[0] == PAGE_NULL) {
		*p = NULL;
		return true;
	} else if (tag[0] == PAGE_NOTHING) {
		base = nothing;
		length = sizeof(nothing);
	} else if (tag[0] == PAGE_NT) {
		base = NTARAM;
		length = 0x800;
	} else if (tag[0] >= PAGE_PRG && tag[0] < PAGE_PRG + 32) {
		base = PRGptr[tag[0] - PAGE_PRG];
		length = PRGsize[tag[0] - PAGE_PRG];
	} else if (tag[0] >= PAGE_CHR && tag[0] < PAGE_CHR + 32) {
		base = CHRptr[tag[0] - PAGE_CHR];
		length = CHRsize[tag[0] - PAGE_CHR];
	}
	if (!base || tag[1] > length || length - tag[1] < size) {
		return false;
	}
	*p = base + tag[1];
	return true;
}

// A state's page tags (in extra, past the board's own state) checked before any of the state is
// taken: each one this build can't name, or that isn't a whole page of its chip, refuses the state
// (one it didn't recognise when saving it leaves as the run has it, as fceuLoadExtra() does)
static bool fceuLoaded(struct NES* n, const uint8_t* extra) {
	(void) n;
	size_t size = sizeof(X.IRQlow);
	for (int i = 0; i < exCount; i++) {
		size += exState[i].s;
	}
	uint32_t tags[PAGE_COUNT][2];
	memcpy(tags, extra + size, sizeof(tags));
	uint8_t* p;
	for (int i = 0; i < PAGE_COUNT; i++) {
		if (tags[i][0] != PAGE_UNKNOWN && !pageFrom(tags[i], i < 32 ? 0x800 : 0x400, &p)) {
			return false;
		}
	}
	return true;
}

static size_t fceuSaveExtra(struct NES* n, uint8_t* out) {
	size_t size = sizeof(X.IRQlow);
	if (out) {
		memcpy(out, &X.IRQlow, sizeof(X.IRQlow));
	}
	for (int i = 0; i < exCount; i++) {
		if (out) {
			memcpy(out + size, exState[i].v, exState[i].s);
		}
		size += exState[i].s;
	}
	if (out) {
		uint32_t tags[PAGE_COUNT][2];
		for (int i = 0; i < 32; i++) {
			pageTag(Page[i] ? Page[i] + (i << 11) : NULL, tags[i]);
		}
		for (int i = 0; i < 8; i++) {
			pageTag(VPage[i] + (i << 10), tags[32 + i]);
		}
		for (int i = 0; i < 4; i++) {
			pageTag(vnapage[i], tags[40 + i]);
		}
		memcpy(out + size, tags, sizeof(tags));
		memcpy(out + size + sizeof(tags), PRGIsRAM, sizeof(PRGIsRAM));
		out[size + sizeof(tags) + sizeof(PRGIsRAM)] = PPUCHRRAM;
		out[size + sizeof(tags) + sizeof(PRGIsRAM) + 1] = PPUNTARAM;
	}
	return size + PAGE_COUNT * 2 * sizeof(uint32_t) + sizeof(PRGIsRAM) + 2;
}

// Read handlers that read the ROM as CartBR does on some pages, as the board's state says
static struct {
	readfunc func;
	int (*plain)(int page);
} plainReads[8];
static int plainReadCount;
// The board's PPU_hook raises no IRQ (FCEU_PPUHookNoIRQ())
static bool ppuHookNoIrq;

void FCEU_PPUHookNoIRQ(void) {
	ppuHookNoIrq = true;
}

// The addresses the board's PPU_hook acts on (FCEU_PPUHookWatch()), none for all
static struct {
	uint32_t mask, value;
} hookWatch[4];
static int hookWatchCount;

void FCEU_PPUHookWatch(uint32_t mask, uint32_t value) {
	if (hookWatchCount < 4) {
		hookWatch[hookWatchCount].mask = mask;
		hookWatch[hookWatchCount].value = value;
		hookWatchCount++;
	}
}

// The hook is called from pattern reads, not shown the bus (FCEU_PPUHookOnFetch())
static bool hookOnFetch;
// The hook ignores being given the same address again (FCEU_PPUHookIgnoresRepeats())
static bool hookIgnoresRepeats;

void FCEU_PPUHookIgnoresRepeats(void) {
	hookIgnoresRepeats = true;
}

void FCEU_PPUHookOnFetch(void) {
	hookOnFetch = true;
}

static inline bool hookWatches(uint32_t address) {
	if (!hookWatchCount) {
		return true;
	}
	for (int i = 0; i < hookWatchCount; i++) {
		if ((address & hookWatch[i].mask) == hookWatch[i].value) {
			return true;
		}
	}
	return false;
}

// How many CPU cycles and PPU dots the board's hooks can pass before changing the IRQ, if it says,
// for the hook that was set when it said (boards switching chips switch hooks)
static int (*cpuHookQuietFn)(void);
static void (FP_FASTAPASS(1) *cpuHookQuietFor)(int);
static int (*ppuHookQuietFn)(void);
static void (FP_FASTAPASS(1) *ppuHookQuietFor)(uint32_t);
#define cpuHookQuiet (MapIRQHook && MapIRQHook == cpuHookQuietFor ? cpuHookQuietFn : NULL)
#define ppuHookQuiet (PPU_hook && PPU_hook == ppuHookQuietFor ? ppuHookQuietFn : NULL)

void FCEU_SetCPUHookQuiet(int (*cycles)(void)) {
	cpuHookQuietFn = cycles;
	cpuHookQuietFor = MapIRQHook;
}

uint16_t FCEU_CPUAddressBus(void) {
	return nes->cpu.addressBus;
}

void FCEU_SetPPUHookQuiet(int (*dots)(void)) {
	ppuHookQuietFn = dots;
	ppuHookQuietFor = PPU_hook;
}

static int (*hbQuietFn)(void);
static void (*hbQuietFor)(void);
#define hbQuiet (GameHBIRQHook && GameHBIRQHook == hbQuietFor ? hbQuietFn : NULL)

void FCEU_SetHBIRQQuiet(int (*clocks)(void)) {
	hbQuietFn = clocks;
	hbQuietFor = GameHBIRQHook;
}

void FCEU_SetPlainRead(readfunc func, int (*plain)(int page)) {
	for (int i = 0; i < plainReadCount; i++) {
		if (plainReads[i].func == func) {
			plainReads[i].plain = plain;
			return;
		}
	}
	if (plainReadCount < (int) (sizeof(plainReads) / sizeof(plainReads[0]))) {
		plainReads[plainReadCount].func = func;
		plainReads[plainReadCount].plain = plain;
		plainReadCount++;
	}
}

static bool plainRead(readfunc f, int page) {
	for (int i = 0; i < plainReadCount; i++) {
		if (plainReads[i].func == f) {
			return plainReads[i].plain(page) != 0;
		}
	}
	return false;
}

static void syncChr(void);
static void setWatch(struct NES* n);
static void syncHooks(void);

// 4 KB pages made of two 2 KB ROM banks that aren't next to each other, copied whole so the CPU reads
// them as it does any page (shadowSrc: where each half came from). A flash board writes its ROM, so
// after a board write they're copied again.
static uint8_t shadow[16][0x1000];
static const uint8_t* shadowSrc[16][2];
static uint16_t shadowed;
static bool shadowStale;

// Copies the banks from FCEUmm's tables into the NES's
static void syncPages(void) {
	static readfunc pageRead[16];
	dirty = false;
	if (handlersDirty) {
		for (int p = 4; p < 16; p++) {
			if (!(handlerPages & (1 << p))) {
				continue;
			}
			uint32_t start = p == 4 ? 0x4020 : p << 12;
			readfunc f = ARead[start];
			for (uint32_t a = start + 1; a < (uint32_t) (p + 1) << 12 && f; a++) {
				if (ARead[a] != f) {
					f = NULL;
				}
			}
			pageRead[p] = f;
		}
		handlerPages = 0;
		handlersDirty = false;
	}
	uint16_t hooks = 0;
	for (int p = 4; p < 16; p++) {
		readfunc f = pageRead[p];
		uint8_t* page = Page[p * 2];
		nes->prgPages[p] = NULL;
		nes->prgWritable[p] = false;
		bool const plain = f == CartBR || f == CartBROB || (f && plainRead(f, p));
		if (plain && page == Page[p * 2 + 1]) {
			nes->prgPages[p] = page ? page + (p << 12) : NULL;
			shadowed &= ~(1 << p);
		} else if (plain && page && Page[p * 2 + 1] && !PRGIsRAM[p * 2] && !PRGIsRAM[p * 2 + 1]) {
			const uint8_t* lo = page + (p << 12);
			const uint8_t* hi = Page[p * 2 + 1] + (p << 12) + 0x800;
			if (shadowStale || !(shadowed & (1 << p)) || shadowSrc[p][0] != lo || shadowSrc[p][1] != hi) {
				memcpy(shadow[p], lo, 0x800);
				memcpy(shadow[p] + 0x800, hi, 0x800);
				shadowSrc[p][0] = lo;
				shadowSrc[p][1] = hi;
			}
			shadowed |= 1 << p;
			nes->prgPages[p] = shadow[p];
		} else {
			shadowed &= ~(1 << p);
			if (f != ANull) {
				hooks |= 1 << p;
			}
		}
	}
	shadowStale = false;
	nes->readHooks = hooks;
	syncChr();
}

// Copies only the CHR and name table banks
static void syncChr(void) {
	chrDirty = false;
	for (int i = 0; i < 8; i++) {
		nes->chrPages[i] = VPage[i] + (i << 10);
		nes->chrWritable[i] = (PPUCHRRAM >> i) & 1;
	}
	for (int i = 0; i < 4; i++) {
		nes->chrPages[8 + i] = nes->chrPages[12 + i] = vnapage[i];
		nes->chrWritable[8 + i] = nes->chrWritable[12 + i] = (PPUNTARAM >> i) & 1;
	}
}

static void fceuLoadExtra(struct NES* n, const uint8_t* in) {
	nes = n;
	memcpy(&X.IRQlow, in, sizeof(X.IRQlow));
	size_t size = sizeof(X.IRQlow);
	for (int i = 0; i < exCount; i++) {
		memcpy(exState[i].v, in + size, exState[i].s);
		size += exState[i].s;
	}
	if (GameStateRestore) {
		GameStateRestore(1);
	}
	uint32_t tags[PAGE_COUNT][2];
	memcpy(tags, in + size, sizeof(tags));
	uint8_t* p;
	for (int i = 0; i < 32; i++) {
		if (pageFrom(tags[i], 0x800, &p)) {
			Page[i] = p ? p - (i << 11) : NULL;
		}
	}
	for (int i = 0; i < 8; i++) {
		if (pageFrom(tags[32 + i], 0x400, &p) && p) {
			VPage[i] = p - (i << 10);
		}
	}
	for (int i = 0; i < 4; i++) {
		if (pageFrom(tags[40 + i], 0x400, &p) && p) {
			vnapage[i] = p;
		}
	}
	memcpy(PRGIsRAM, in + size + sizeof(tags), sizeof(PRGIsRAM));
	PPUCHRRAM = in[size + sizeof(tags) + sizeof(PRGIsRAM)];
	PPUNTARAM = in[size + sizeof(tags) + sizeof(PRGIsRAM) + 1];
	shadowStale = true;
	syncPages();
	// The hooks as the state's board state has them (a board switching chips switches hooks, and the
	// run before the load may have left others), shown the bus or not as this build does
	syncHooks();
}

static inline void enter(struct NES* n) {
	nes = n;
	timestamp = (uint32_t) n->cpu.cycles;
	scanline = n->ppu.scanline;
	RefreshAddr = n->ppu.v;
}

// A PPU_hook is shown the bus, or called from the fast PPU's pattern fetches (FCEU_PPUHookOnFetch())
static inline bool onFetch(const struct NES* n) {
	return PPU_hook && hookOnFetch && !n->exactPpu;
}

// The hook (and PPU) setWatch() last set the NES up for, so leave() can tell cheaply when to again
static void (FP_FASTAPASS(1) *watchedHook)(uint32_t);
static bool watchedExact;

static void setWatch(struct NES* n) {
	n->watchPpuBus = PPU_hook && !onFetch(n);
	n->ppuReadHook = onFetch(n);
	watchedHook = PPU_hook;
	watchedExact = n->exactPpu;
}

// Boards that switch between chips switch hooks too
static const struct Board* hookBoard(void) {
	return !MapIRQHook ? &boardFceu : cpuHookQuiet ? &boardFceuBatch : &boardFceuCycle;
}

static void syncHooks(void) {
	const struct Board* board = hookBoard();
	setWatch(nes);
	if (nes->board != board) {
		nes->board = board;
		nes->slowCycles = nes->ppuEveryCycle || board->cpuCycle || nes->exactTiming;
		// A batched hook starts from the cycle it's switched to; the others run each cycle or not at all
		nes->boardPending = 0;
		nes->boardQuiet = board->cpuCycles ? 0 : 0xFFFF;
	}
}

static inline void leave(void) {
	if (__builtin_expect(dirty | chrDirty, 0)) {
		if (dirty) {
			syncPages();
		} else {
			syncChr();
		}
	}
	if (nes->board != hookBoard() || PPU_hook != watchedHook || (hookOnFetch && nes->exactPpu != watchedExact)) {
		syncHooks();
	}
}

// The rendering's fetches go to the hook before their reads, as the bus showed them; the CPU's $2007
// reads don't (the bus shows v while rendering is off, Board.busShownBlank, and not in vblank)
static uint8_t fceuPpuRead(struct NES* n, uint16_t address) {
	const struct Ppu* ppu = &n->ppu;
	bool const fetch = (ppu->showBg || ppu->showSprites) && (ppu->scanline < 240 || ppu->scanline == (n->region == REGION_NTSC ? 261 : 311));
	if (fetch && address < 0x2000 && PPU_hook && hookWatches(address)) {
		enter(n);
		PPU_hook(address);
		leave();
	}
	uint8_t* page = n->chrPages[address >> 10];
	return page ? page[address & 0x3FF] : 0;
}

static void fceuWrite(struct NES* n, uint16_t address, uint8_t value) {
	// Plain RAM, or nothing there: nothing for the board's hooks to see (fceuWritesFollowPpu())
	if (BWrite[address] == CartBW || BWrite[address] == BNull) {
		X.DB = value;
		BWrite[address](address, value);
		return;
	}
	// A batched CPU-cycle hook as it is at this write, its quiet stretch worked out again after
	nesBoardWriteSync(n);
	enter(n);
	X.DB = value;
	BWrite[address](address, value);
	// It may have written a flash ROM's banks
	if (shadowed) {
		shadowStale = dirty = true;
	}
	// The write may have changed what the PPU-side IRQ bound depends on (its enable, its counter)
	n->mapperQuietTicks = 0;
	// The board's state may have changed which pages read plainly
	if (plainReadCount) {
		dirty = true;
	}
	leave();
}

// A board's handler on a PPU register (FFE's CHR RAM lock, 195's and 252's CHR RAM pages on $2007),
// run on what the CPU writes there before arqNES's PPU takes it; the board passes it on to FCEUmm's
// PPU, which here is nothing
static void fceuRegisterWrite(struct NES* n, uint16_t address, uint8_t value) {
	if (BWrite[address] == BNull) {
		return;
	}
	nesBoardWriteSync(n);
	enter(n);
	X.DB = value;
	BWrite[address](address, value);
	n->mapperQuietTicks = 0;
	leave();
}

// A write to plain PRG RAM, or to nothing, leaves the PPU and the board's IRQ alone
static bool fceuWritesFollowPpu(struct NES* n, uint16_t address, uint8_t value) {
	(void) n;
	(void) value;
	return BWrite[address] != CartBW && BWrite[address] != BNull;
}

static uint8_t fceuRead(struct NES* n, uint16_t address) {
	if (address < 0x4020) {
		return n->cpu.openBus;
	}
	if (n->board->cpuCycles) {
		nesBoardSync(n);
	}
	enter(n);
	X.DB = n->cpu.openBus;
	uint8_t value = ARead[address](address);
	leave();
	return value;
}

static void fceuCycle(struct NES* n) {
	enter(n);
	if (MapIRQHook) {
		MapIRQHook(1);
	}
	leave();
}

// A CPU-cycle hook whose board says how long it stays quiet: run a cycle at a time, a batch at once
static void fceuCycles(struct NES* n, int cycles) {
	enter(n);
	for (int i = 0; i < cycles && MapIRQHook; i++) {
		MapIRQHook(1);
	}
	leave();
}

static int fceuQuiet(struct NES* n) {
	(void) n;
	int (*const fn)(void) = cpuHookQuiet;
	int const quiet = fn ? fn() : 0;
	return quiet < 0 ? 0 : quiet < 0xFFFE ? quiet : 0xFFFE;
}

// FCEUmm's renderer shows its boards the name table and pattern fetches, not the attribute ones,
// which come with A13 still high from the name table's: name table addresses go to the board as
// A13 rises
static bool busA13;

// A PPU_hook that raises no IRQ latches banks from the address: the same address again does nothing
static bool fceuBusRepeatsIgnored(struct NES* n) {
	(void) n;
	return ppuHookNoIrq || hookIgnoresRepeats;
}

static void fceuPpuBus(struct NES* n, uint16_t address) {
	bool a13 = (address & 0x3000) == 0x2000;
	bool was = busA13;
	busA13 = a13;
	if (a13 && was) {
		return;
	}
	if (PPU_hook && hookWatches(address)) {
		enter(n);
		PPU_hook(address);
		leave();
	}
}

// FCEUmm clocks these in hblank of each rendered line and the pre-render line: here, at the start
// of the next
static void fceuScanline(struct NES* n, int line) {
	struct Ppu* ppu = &n->ppu;
	if (!(ppu->showBg || ppu->showSprites)) {
		return;
	}
	enter(n);
	if (GameHBIRQHook && !(ppu->spriteTable && ppu->bgTable && !ppu->tall)) {
		GameHBIRQHook();
	}
	if (GameHBIRQHook2) {
		GameHBIRQHook2();
	}
	leave();
}

// Dots before the scanline hooks can change the IRQ: they run at dot 0 of lines 0-240 while rendering
// (fceuScanline()), and GameHBIRQHook may say how many of its calls pass first (FCEU_SetHBIRQQuiet())
static int hbQuietDots(struct NES* n) {
	if (!GameHBIRQHook && !GameHBIRQHook2) {
		return 1 << 20;
	}
	int (*const fn)(void) = hbQuiet;
	int const clocks = GameHBIRQHook2 || !fn ? 0 : fn();
	if (clocks >= 0xFFFF) {
		return 1 << 20;
	}
	int const pre = n->region == REGION_NTSC ? 261 : 311;
	int line = n->ppu.scanline, dot = n->ppu.dot, passed = 0, points = clocks + 1;
	for (int guard = 0; guard < 3 * (pre + 1); guard++) {
		passed += 341 - dot;
		dot = 0;
		if (line == pre) {
			// The pre-render line may skip its last dot
			line = 0;
			passed--;
		} else {
			line++;
		}
		if (line <= 240 && --points == 0) {
			// The last call's line, and its dot 0, as the one-line bound had it: the PPU catches up on
			// whole dots, so a bound reaching further ahead keeps a dot's margin
			return clocks ? passed - 1 : passed > 1 ? passed : 1;
		}
	}
	return 1 << 20;
}

static int fceuIrqQuietDots(struct NES* n) {
	if (PPU_hook && !ppuHookNoIrq) {
		if (!ppuHookQuiet) {
			return 8;
		}
		// The board's own bound, and the scanline hooks' if it has them; a register access still on
		// its way moves the bus sooner
		const struct Ppu* ppu = &n->ppu;
		if (ppu->delay2001 | ppu->delay2006 | ppu->vramReadStep | ppu->vramWriteStep) {
			return 0;
		}
		int const dots = ppuHookQuietFn();
		int const line = hbQuietDots(n);
		return dots < 0 ? 0 : dots < line ? dots : line;
	}
	return hbQuietDots(n);
}

// FCEUmm boards follow the PPU only through their PPU and scanline hooks: without them a read can't
// depend on where the PPU is (multicarts reading the whole ROM through their own handler)
static bool fceuReadsFollowPpu(struct NES* n) {
	(void) n;
	return (PPU_hook && !ppuHookNoIrq) || GameHBIRQHook || GameHBIRQHook2;
}

// Whole tiles may show the board their fetches (renderTilesShown()): its PPU_hook only switches banks
// (scanline hooks run at the start of each line, whatever the fetches do)
static bool fceuTilesShowBus(struct NES* n) {
	(void) n;
	return ppuHookNoIrq || ppuHookQuiet;
}

static void fceuSync(struct NES* n) {
	nes = n;
	syncPages();
}

static const struct {
	int mapper;
	void (*init)(CartInfo*);
} mappers[] = {
#include "mappers.inc"
};

static void (*findInit(int mapper))(CartInfo*) {
	for (size_t i = 0; i < sizeof(mappers) / sizeof(mappers[0]); i++) {
		if (mappers[i].mapper == mapper) {
			return mappers[i].init;
		}
	}
	return NULL;
}

static uint8_t* pow2Copy(const uint8_t* data, uint32_t size, uint32_t* allocated) {
	uint32_t p = uppow2(size);
	uint8_t* copy = malloc(p);
	memset(copy, 0xFF, p);
	memcpy(copy, data, size);
	*allocated = p;
	return copy;
}

static void unload(void) {
	if (!loaded) {
		return;
	}
	// A board's registers are the file's statics, and few boards set them all at power-on: they'd start
	// the next game, or this one switched off and on, as they were left
	for (int i = exBoard; i < exCount; i++) {
		memset(exState[i].v, 0, exState[i].s);
	}
	if (info.Close) {
		info.Close();
	}
	free(ROM);
	free(VROM);
	ROM = VROM = NULL;
	loaded = false;
}

static void power(struct NES* n) {
	struct Cart* cart = &n->cart;
	// A board's own save buffer goes with the board, so what's in it is kept for the next one
	uint8_t* kept = NULL;
	uint32_t keptSize = 0;
	if (cart->wramBorrowed && cart->wram) {
		keptSize = cart->wramSize;
		kept = malloc(keptSize);
		if (kept) {
			memcpy(kept, cart->wram, keptSize);
		}
	}
	unload();
	const uint8_t* h = cart->header;
	memset(&info, 0, sizeof(info));
	memset(&X, 0, sizeof(X));
	GameHBIRQHook = GameHBIRQHook2 = NULL;
	PPU_hook = NULL;
	MapIRQHook = NULL;
	GameStateRestore = NULL;
	memset(&GameExpSound, 0, sizeof(GameExpSound));
	trainerpoo = cart->hasTrainer ? cart->trainer : NULL;
	MiscROM = cart->misc;
	PAL = cart->region == REGION_PAL;
	dendy = cart->region == REGION_DENDY;
	fceuRam = n->ram;
	fceuNtaram = n->ppu.ntRam;

	memcpy(&head, h, sizeof(head));
	info.iNES2 = cart->nes2;
	info.mapper = cart->mapper;
	info.submapper = cart->submapper;
	info.emulatorRules = nesEmulatorRules(n);
	info.mirror = cart->mirroring == MIRROR_FOUR ? 2 : cart->mirroring == MIRROR_VERTICAL;
	info.battery = cart->battery;
	info.region = cart->region == REGION_PAL ? 1 : cart->region == REGION_DENDY ? 3 : 0;
	info.miscROMSize = cart->miscSize;
	info.miscROMNumber = h[14] & 3;
	info.PRGRomSize = cart->prgSize;
	info.CHRRomSize = cart->chrRam ? 0 : cart->chrSize;
	if (info.iNES2) {
		info.PRGRamSize = cart->wramSize - cart->batterySize;
		info.PRGRamSaveSize = cart->batterySize;
		info.CHRRamSize = cart->chrRam ? cart->chrSize : cart->vramSize;
	}
	memset(&gameInfo, 0, sizeof(gameInfo));

	ResetCartMapping();
	ResetExState(NULL, NULL);
	plainReadCount = 0;
	shadowed = 0;
	shadowStale = true;
	ppuHookNoIrq = false;
	hookWatchCount = 0;
	hookOnFetch = false;
	hookIgnoresRepeats = false;
	cpuHookQuietFn = NULL;
	cpuHookQuietFor = NULL;
	hbQuietFn = NULL;
	hbQuietFor = NULL;
	ppuHookQuietFn = NULL;
	ppuHookQuietFor = NULL;
	SetReadHandler(0, 0xFFFF, NULL);
	SetWriteHandler(0, 0xFFFF, NULL);
	SetReadHandler(0, 0x1FFF, ARAM);
	SetWriteHandler(0, 0x1FFF, BRAM);
	uint32_t size;
	ROM = pow2Copy(cart->prg, cart->prgSize, &size);
	ROM_size = cart->prgSize >> 14;
	SetupCartPRGMapping(0, ROM, size, 0);
	if (info.CHRRomSize) {
		VROM = pow2Copy(cart->chr, cart->chrSize, &size);
		VROM_size = cart->chrSize >> 13;
		SetupCartCHRMapping(0, VROM, size, 0);
	} else {
		uint32_t chrRam;
		if (info.iNES2) {
			chrRam = info.CHRRamSize + info.CHRRamSaveSize;
			if (!chrRam) {
				chrRam = info.CHRRamSize = 0x10000;
			}
		} else {
			switch (cart->mapper) {
			case 13:
				chrRam = 0x4000;
				break;
			case 6:
			case 28:
			case 29:
			case 30:
			case 45:
			case 96:
			case 513:
				chrRam = 0x8000;
				break;
			case 176:
				chrRam = 0x20000;
				break;
			case 268:
				chrRam = 0x40000;
				break;
			default:
				chrRam = 0x2000;
				break;
			}
			info.CHRRamSize = chrRam;
		}
		VROM = calloc(1, chrRam);
		VROM_size = 0;
		UNIFchrrama = VROM;
		SetupCartCHRMapping(0, VROM, chrRam, 1);
		AddExState(VROM, chrRam, 0, "CHRR");
	}
	if (cart->mirroring == MIRROR_FOUR) {
		SetupCartMirroring(4, 1, cart->extraNt);
		AddExState(cart->extraNt, sizeof(cart->extraNt), 0, "EXNR");
	} else {
		SetupCartMirroring(info.mirror, 0, NULL);
	}

	exBoard = exCount;
	findInit(cart->mapper)(&info);
	loaded = true;
	if (info.Power) {
		info.Power();
	}
	if (trainerpoo) {
		for (int x = 0; x < 512; x++) {
			X6502_DMW(0x7000 + x, trainerpoo[x]);
		}
	}

	// The board's battery RAM (or flash, or CHR RAM) becomes the cartridge's. Some boards' buffers are
	// static or their ROM, so the board keeps them.
	if (info.SaveGame[0] && info.SaveGameLen[0] && info.SaveGame[0] != cart->wram) {
		uint8_t* save = info.SaveGame[0];
		bool rom = (save >= PRGptr[0] && save < PRGptr[0] + PRGsize[0]) || (save >= CHRptr[0] && save < CHRptr[0] + CHRsize[0]);
		if (kept) {
			memcpy(save, kept, keptSize < info.SaveGameLen[0] ? keptSize : info.SaveGameLen[0]);
		} else if (!rom && !info.SaveGameFlash) {
			// Battery RAM starts as the cart's does ($FF), unlike flash or CHR RAM
			memcpy(save, cart->wram, cart->wramSize < info.SaveGameLen[0] ? cart->wramSize : info.SaveGameLen[0]);
		}
		if (!cart->wramBorrowed) {
			free(cart->wram);
		}
		cart->wram = info.SaveGame[0];
		cart->wramBorrowed = true;
		cart->wramSize = cart->batterySize = info.SaveGameLen[0];
	}
	free(kept);
}

static void fceuReset(struct NES* n, bool hard) {
	nes = n;
	if (hard || !loaded) {
		power(n);
	} else if (info.Reset) {
		info.Reset();
	}
	n->board = hookBoard();
	setWatch(n);
	handlerPages = 0xFFF0;
	handlersDirty = true;
	syncPages();
}

const struct Board boardFceu = {
	.name = "FCEUmm", .reset = fceuReset, .write = fceuWrite, .writesFollowPpu = fceuWritesFollowPpu, .registerWrite = fceuRegisterWrite, .read = fceuRead, .ppuBus = fceuPpuBus, .ppuRead = fceuPpuRead, .busShownBlank = true, .busRepeatsIgnored = fceuBusRepeatsIgnored,
	.irqQuietDots = fceuIrqQuietDots, .scanline = fceuScanline, .sync = fceuSync, .loaded = fceuLoaded, .saveExtra = fceuSaveExtra,
	.readsFollowPpu = fceuReadsFollowPpu, .tilesShowBus = fceuTilesShowBus,
	.loadExtra = fceuLoadExtra,
};

const struct Board boardFceuCycle = {
	.name = "FCEUmm", .reset = fceuReset, .write = fceuWrite, .writesFollowPpu = fceuWritesFollowPpu, .registerWrite = fceuRegisterWrite, .read = fceuRead, .ppuBus = fceuPpuBus, .ppuRead = fceuPpuRead, .busShownBlank = true, .busRepeatsIgnored = fceuBusRepeatsIgnored,
	.cpuCycle = fceuCycle, .irqQuietDots = fceuIrqQuietDots, .scanline = fceuScanline, .sync = fceuSync,
	.readsFollowPpu = fceuReadsFollowPpu, .tilesShowBus = fceuTilesShowBus,
	.loaded = fceuLoaded, .saveExtra = fceuSaveExtra, .loadExtra = fceuLoadExtra,
};

const struct Board boardFceuBatch = {
	.name = "FCEUmm", .reset = fceuReset, .write = fceuWrite, .writesFollowPpu = fceuWritesFollowPpu, .registerWrite = fceuRegisterWrite, .read = fceuRead, .ppuBus = fceuPpuBus, .ppuRead = fceuPpuRead, .busShownBlank = true, .busRepeatsIgnored = fceuBusRepeatsIgnored,
	.cpuCycles = fceuCycles, .cpuQuiet = fceuQuiet, .irqQuietDots = fceuIrqQuietDots, .scanline = fceuScanline,
	.sync = fceuSync, .readsFollowPpu = fceuReadsFollowPpu, .tilesShowBus = fceuTilesShowBus,
	.loaded = fceuLoaded, .saveExtra = fceuSaveExtra, .loadExtra = fceuLoadExtra,
};

const struct Board* fceuFind(int mapper) {
	return findInit(mapper) ? &boardFceu : NULL;
}
