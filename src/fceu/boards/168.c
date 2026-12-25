/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2009 CaH4e3
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 */

#include "mapinc.h"

static uint8_t reg;
/* arqNES: a 4040 counts CPU cycles while the latch at $C000-$FFFF lets it, and its 1024s bit is the IRQ line */
static uint8_t IRQStop;
static uint16_t IRQCount;
static uint8_t *CHRRAM = NULL;
static uint32_t CHRRAMSIZE;

static SFORMAT StateRegs[] =
{
	{ &reg, 1, "REGS" },
	{ &IRQStop, 1, "IRQS" },
	{ &IRQCount, 2 | FCEUSTATE_RLSB, "IRQC" },
	{ 0 }
};

static void Sync(void) {
	setchr4r(0x10, 0x0000, 0);
	setchr4r(0x10, 0x1000, reg & 0x0f);
	setprg16(0x8000, reg >> 6);
	setprg16(0xc000, ~0);
}

static DECLFW(M168Write) {
	reg = V;
	Sync();
}

static DECLFW(M168Dummy) {
}

static void M168Line(void) {
	if (IRQCount & 1024)
		X6502_IRQBegin(FCEU_IQEXT);
	else
		X6502_IRQEnd(FCEU_IQEXT);
}

/* arqNES: data bit 2, as the boards RacerMate sold were wired (NESdev Wiki) */
static DECLFW(M168WriteIRQ) {
	IRQStop = V & 4;
	if (IRQStop) {
		IRQCount = 0;
		M168Line();
	}
}

static void FP_FASTAPASS(1) M168IRQHook(int a) {
	if (!IRQStop) {
		uint16_t const was = IRQCount;
		IRQCount = (IRQCount + a) & 4095;
		if ((was ^ IRQCount) & 1024)
			M168Line();
	}
}

/* arqNES: CPU cycles before M168IRQHook can change the IRQ line (FCEU_SetCPUHookQuiet()) */
static int M168IRQHookQuiet(void) {
	return IRQStop ? 0xFFFF : 1023 - (IRQCount & 1023);
}

static void M168Power(void) {
	reg = 0;
	IRQStop = 0;
	IRQCount = 0;
	Sync();
	SetWriteHandler(0x4020, 0x7fff, M168Dummy);
	SetWriteHandler(0x8000, 0xBFFF, M168Write);
	SetWriteHandler(0xC000, 0xFFFF, M168WriteIRQ);
	SetReadHandler(0x8000, 0xFFFF, CartBR);
}

static void M168Close(void) {
	if (CHRRAM)
		FCEU_gfree(CHRRAM);
	CHRRAM = NULL;
}

static void StateRestore(int version) {
	Sync();
}

void Mapper168_Init(CartInfo *info) {
	info->Power = M168Power;
	info->Close = M168Close;
	MapIRQHook = M168IRQHook;
	FCEU_SetCPUHookQuiet(M168IRQHookQuiet);
	GameStateRestore = StateRestore;
	AddExState(&StateRegs, ~0, 0, 0);

	CHRRAMSIZE = 8192 * 8;
	CHRRAM = (uint8_t*)FCEU_gmalloc(CHRRAMSIZE);
	SetupCartCHRMapping(0x10, CHRRAM, CHRRAMSIZE, 1);
	AddExState(CHRRAM, CHRRAMSIZE, 0, "CRAM");
	/* arqNES: the battery keeps the second of the two 32 KB chips */
	if (info->battery) {
		info->SaveGame[0] = CHRRAM + CHRRAMSIZE / 2;
		info->SaveGameLen[0] = CHRRAMSIZE / 2;
	}
}
