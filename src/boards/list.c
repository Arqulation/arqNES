/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "board.h"

// Boards by iNES/NES 2.0 mapper number

const struct Board* boardFind(const struct Cart* cart) {
	int mapper = cart->mapper, submapper = cart->submapper;
	switch (mapper) {
	case 111:
		// GTROM has only CHR RAM; with CHR ROM it's the number's older board
		return cart->chrRam ? fceuFind(mapper) : &boardMmc1Parallel;
	case 0:
		return cart->prgSize == 0xC000 ? &boardNrom368 : &boardNrom;
	case 256:
		return !cart->nes2 || (cart->header[7] & 3) != 3 ? &boardOneBus : (cart->header[13] & 0x0F) == 10 ? &boardVt369 :
			(cart->header[13] & 0x0F) == 9 ? &boardVt32 : &boardOneBus;
	case 20:
		return &boardFds;
	case CABINET_MAPPER:
		return cabinetFind(submapper);
	case NSF_MAPPER:
		return &boardNsf;
	case 122:
		return &boardJy043;
	case 127:
		return &board127;
	case 99:
		return &boardVs99;
	case 347:
		return &boardKaiser7030;
	case 169:
		return &boardYuxing;
	case 515:
		return &boardKaraoke;
	case 547:
		return &boardQta;
	case 1:
		return &boardMmc1;
	case 2:
		return &boardUxrom;
	case 3:
		return &boardCnrom;
	case 4:
		return submapper == 1 ? &boardMmc6 : &boardMmc3;
	case 5:
		return &boardMmc5;
	case 7:
		return &boardAxrom;
	case 9:
	case 10:
		return &boardMmc2;
	case 16:
	case 153:
	case 157:
	case 159:
		return &boardBandai;
	case 18:
		return &boardSs88006;
	case 19:
		return &boardNamco163;
	case 21:
	case 25:
		return submapper == 3 ? &boardVrc2 : &boardVrc24;
	case 22:
		return &boardVrc2;
	case 23:
		return submapper == 3 ? &boardVrc2 : &boardVrc24;
	case 24:
	case 26:
		return &boardVrc6;
	case 33:
		return &boardTc0190;
	case 64:
	case 158:
		return &boardRambo;
	case 73:
		return &boardVrc3;
	case 75:
		return &boardVrc1;
	case 85:
		return &boardVrc7;
	case 215:
		return &board8237;
	case 35:
	case 90:
	case 209:
	case 211:
		return &boardJy;
	case 69:
		return &boardFme7;
	case 76:
		return &boardNamco3446;
	case 88:
		return &boardNamco3433;
	case 95:
		return &boardNamco3425;
	case 118:
		return &boardTxsrom;
	case 119:
		return &boardTqrom;
	case 176:
		return &boardFk23c;
	case 268:
		return &boardCoolboy;
	case 137:
	case 138:
	case 139:
	case 141:
		return &boardS8259;
	case 133:
	case 145:
	case 148:
	case 149:
		return &boardSachenLatch;
	case 143:
		return &boardTca01;
	case 150:
	case 243:
		return &boardS74ls374n;
	case 154:
		return &boardNamco3453;
	case 206:
		return &boardNamco108;
	case 210:
		return &boardNamco175;
	case 31:
		return &board31;
	case 218:
		return &board218;
	case 260:
		return &board260;
	case 314:
		return &board314;
	case 399:
		return &board399;
	case 284:
		return &boardDrip;
	case 682:
		return &boardRainbow;
	case 412:
		return &board412;
	default: {
		const struct Board* board = discreteFind(mapper, submapper);
		return board ? board : fceuFind(mapper);
	}
	}
}
