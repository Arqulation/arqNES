/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// strcasestr
#define _GNU_SOURCE
#include "libretro.h"
#include "board.h"
#include "par.h"
#include "genie.h"
#include "composite.h"
#include "keypages.h"
#include "options.h"
#include "stickdpad.h"
#include "migrate.h"
#include "arcade.h"

#include <file/archive_file.h>
#include <file/file_path.h>
#include <lists/string_list.h>
#include <zlib.h>

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

// The libretro core: one NES, its picture through an NTSC palette, its sound at 48 kHz, two pads.

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;

static struct NES nes;
static bool loaded;
// Pro Action Replay (see the game on top, further down)
enum { PAR_CHOICES = RETRO_NUM_CORE_OPTION_VALUES_MAX - 2, PAR_NAME = 256 };
static struct retro_core_option_v2_definition* parOption;
static char parGames[PAR_CHOICES][PAR_NAME], parLabels[PAR_CHOICES][PAR_NAME];
static size_t parGameCount;
static bool parLoaded;
// Which cheat cartridge: the Pro Action Replay or the Game Genie
static bool parIsGenie;
// The Game Genie option: plugged in between the console and the game loaded as content (parTop its
// file name), which keeps its own saves
static bool genieOver;
// Wanted, but not in the system folder: not looked for again until turned off
static bool genieMissing;
// The option as last seen: only a change to it plugs the Game Genie in or out, so one plugged in to
// match a loaded state (netplay's host) stays until the option itself changes
static bool genieOptionWas;
static const char* parName(void) {
	return parIsGenie ? "Game Genie" : "Pro Action Replay";
}
static char parFolder[4096], parSelf[PAR_NAME];
// The game on top (its file name; empty without one), its save file and that as last written
static char parTop[PAR_NAME];
// The game loaded as content (its file name; empty without one)
static char contentName[PAR_NAME];
static char parSave[4096];
static uint8_t* parSaveKept;
static size_t parSaveSize;
static unsigned parSaveFrames;
static uint8_t* parImage;
static size_t parImageSize;

// RetroArch's cheats for the game on top, for the five Cheat Code options
enum { CART_SLOTS = 5, CART_CHEATS = RETRO_NUM_CORE_OPTION_VALUES_MAX - 2 };
struct CartCheat {
	char name[96], code[128];
	int count;
	struct Cheat codes[CART_SLOTS];
};
static struct CartCheat cartCheats[CART_CHEATS];
static size_t cartCheatCount;
static struct retro_core_option_v2_definition* cartCodeOptions[CART_SLOTS];
// The codes chosen as the cartridge last started, a slot each
static char cartCodesIn[CART_SLOTS][128];
static bool parPutGame(const char* name);
static const char* parChosen(void);
static void parWriteSave(bool now);
static void setMemoryMaps(void);

// The NES's 512 colours (palette index and emphasis), from $1000 a VT03's 4096 and from $8000 a VT369's
// 15-bit RGB (src/boards/onebus.c)
static uint16_t palette565[0x10000];

#ifdef __aarch64__
#include <arm_neon.h>

// The same, split into low and high bytes, 64 entries (one emphasis) per four-register table lookup
static uint8_t palette565Low[512], palette565High[512];

// The picture's palette indices to RGB565, sixteen pixels at a time while they share their emphasis
static void convertPicture(uint16_t* out, const uint16_t* in, int count) {
	int emphasis = -1;
	uint8x16x4_t low, high;
	int i = 0;
	for (; i + 16 <= count; i += 16) {
		uint16x8_t const a = vld1q_u16(in + i), b = vld1q_u16(in + i + 8);
		int const first = (in[i] >> 6) & 7;
		uint16x8_t const mask = vdupq_n_u16(0xFFC0), want = vdupq_n_u16(first << 6);
		uint16x8_t const same = vandq_u16(vceqq_u16(vandq_u16(a, mask), want), vceqq_u16(vandq_u16(b, mask), want));
		if (vminvq_u16(same) != 0xFFFF) {
			for (int k = 0; k < 16; k++) {
				out[i + k] = palette565[in[i + k]];
			}
			continue;
		}
		if (first != emphasis) {
			emphasis = first;
			low = vld1q_u8_x4(palette565Low + first * 64);
			high = vld1q_u8_x4(palette565High + first * 64);
		}
		uint8x16_t const index = vandq_u8(vcombine_u8(vmovn_u16(a), vmovn_u16(b)), vdupq_n_u8(0x3F));
		uint8x16x2_t pixels = { { vqtbl4q_u8(low, index), vqtbl4q_u8(high, index) } };
		vst2q_u8((uint8_t*) (out + i), pixels);
	}
	for (; i < count; i++) {
		out[i] = palette565[in[i]];
	}
}
#else
static void convertPicture(uint16_t* out, const uint16_t* in, int count) {
	for (int i = 0; i < count; i++) {
		out[i] = palette565[in[i]];
	}
}
#endif
static uint16_t video[2 * COMPOSITE_WIDTH * NES_HEIGHT];
static int16_t audio[8192];

// A VS. DualSystem's second board, the RAM the two share, and its sound
static struct NES sub;
static uint8_t vsShared[0x800];
static int16_t subAudio[8192];
static uint16_t subPicture[NES_WIDTH * NES_HEIGHT];


static struct OptionChoice regionChoices[] = {
	{ "Auto", -1 },
	{ "NTSC", REGION_NTSC },
	{ "PAL", REGION_PAL },
	{ "Dendy", REGION_DENDY },
};

static struct OptionChoice jumperChoices[] = {
	{ "Auto", -1 },
	{ "0", 0 },
	{ "1", 1 },
	{ "2", 2 },
	{ "3", 3 },
	{ "4", 4 },
	{ "5", 5 },
	{ "6", 6 },
	{ "7", 7 },
	{ "8", 8 },
	{ "9", 9 },
	{ "10", 10 },
	{ "11", 11 },
	{ "12", 12 },
	{ "13", 13 },
	{ "14", 14 },
	{ "15", 15 },
	{ "16", 16 },
	{ "17", 17 },
	{ "18", 18 },
	{ "19", 19 },
	{ "20", 20 },
	{ "21", 21 },
	{ "22", 22 },
	{ "23", 23 },
};

enum { ASPECT_TV, ASPECT_PAR, ASPECT_SQUARE };

#define DEVICE_ID_ZAPPER RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0)
#define DEVICE_ID_PADDLE RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0)
#define DEVICE_ID_MOUSE RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 1)
#define DEVICE_ID_SUBOR_MOUSE RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 2)
#define DEVICE_ID_U_FORCE RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 0)
#define DEVICE_ID_RACERMATE RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 1)
#define DEVICE_ID_PIANO RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_KEYBOARD, 0)
#define DEVICE_ID_POWER_PAD RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0)
#define DEVICE_ID_PAD RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 1)

// Overclocking: frames' worth of extra CPU time, negative for after the picture instead of vblank
static struct OptionChoice overclockChoices[] = {
	{ "Off", 0 },
	{ "2x (vblank)", 1 },
	{ "3x (vblank)", 2 },
	{ "4x (vblank)", 3 },
	{ "2x (after the picture)", -1 },
	{ "3x (after the picture)", -2 },
};

static struct OptionChoice powerRamChoices[] = {
	{ "Mostly $00", POWER_RAM_MOSTLY_00 },
	{ "All $FF", POWER_RAM_FF },
	{ "Runs of $00 and $FF", POWER_RAM_RUNS },
	{ "All $00", POWER_RAM_00 },
};

static struct OptionChoice emulatorRulesChoices[] = {
	{ "Auto", EMULATOR_RULES_AUTO },
	{ "Off", EMULATOR_RULES_OFF },
	{ "On", EMULATOR_RULES_ON },
};

// Turbo: frames per press and release
enum { TURBO_FEWEST = 2, TURBO_MOST = 120 };

static struct OptionChoice onOffChoices[] = {
	{ "Off", 0 },
	{ "On", 1 },
};

#define AUTO (-1)

static struct OptionChoice autoOnOffChoices[] = {
	{ "Auto", AUTO },
	{ "Off", 0 },
	{ "On", 1 },
};

static struct OptionChoice fourPlayerChoices[] = {
	{ "Auto", AUTO },
	{ "Off", 0 },
	{ "Four Score", 1 },
	{ "Famicom adapter", 2 },
};

static struct OptionChoice expansionChoices[] = {
	{ "Auto", AUTO },
	{ "None", EXPANSION_NONE },
	{ "Paddle", EXPANSION_PADDLE },
	{ "Power Pad", EXPANSION_MAT },
	{ "Keyboard", EXPANSION_KEYBOARD },
	{ "Subor Keyboard", EXPANSION_SUBOR_KEYBOARD },
	{ "Hyper Shot", EXPANSION_HYPER_SHOT },
	{ "Punching Bag", EXPANSION_PUNCHING_BAG },
	{ "Party Tap", EXPANSION_PARTY_TAP },
	{ "Pachinko Dial", EXPANSION_PACHINKO },
	{ "Mahjong Panel", EXPANSION_MAHJONG },
	{ "Drawing Tablet", EXPANSION_TABLET },
	{ "Motorcycle", EXPANSION_BIKE },
	{ "Barcode Battler", EXPANSION_BARCODE },
};

enum { AIM_LIGHT_GUN, AIM_MOUSE, AIM_STICK, AIM_STICK_PAN };
enum { SENSOR_OFF = -1, SENSOR_ACCELEROMETER, SENSOR_GYROSCOPE };

static struct OptionChoice aimChoices[] = {
	{ "Light gun", AIM_LIGHT_GUN },
	{ "Mouse", AIM_MOUSE },
	{ "Right stick (absolute)", AIM_STICK },
	{ "Right stick (pan)", AIM_STICK_PAN },
};

static struct OptionChoice sensorChoices[] = {
	{ "Off", SENSOR_OFF },
	{ "Gyroscope", SENSOR_GYROSCOPE },
	{ "Accelerometer", SENSOR_ACCELEROMETER },
};

static struct OptionChoice invertChoices[] = {
	{ "Off", 0 },
	{ "Horizontal", 1 },
	{ "Vertical", 2 },
	{ "Both", 3 },
};

static struct OptionChoice rotationChoices[] = {
	{ "0", 0 },
	{ "90", 1 },
	{ "180", 2 },
	{ "270", 3 },
};

static struct OptionChoice sensitivityChoices[] = {
	{ "25%", 25 },
	{ "50%", 50 },
	{ "75%", 75 },
	{ "100%", 100 },
	{ "150%", 150 },
	{ "200%", 200 },
	{ "300%", 300 },
};

static struct OptionChoice filterChoices[] = {
	{ "Off", COMPOSITE_OFF },
	{ "Composite", COMPOSITE },
	{ "S-Video", COMPOSITE_SVIDEO },
};

// How much darker the rows between the picture's lines are, in 256ths kept
static struct OptionChoice scanlineChoices[] = {
	{ "Off", 256 },
	{ "Light", 192 },
	{ "Medium", 128 },
	{ "Dark", 64 },
};

// A cart sound chip voice's volume and position, applied with Cart Sound Volume's
#define VOICE_OPTION(key, name) \
	{ "arq_nes_volume_" key, name " Volume", NULL, "One voice of the cart's sound chip, on top of Cart Sound Volume.", NULL, \
		"audio", VOLUME_VALUES, "100%" }, \
	{ "arq_nes_pan_" key, name " Position", NULL, NULL, NULL, "audio", PAN_VALUES, "Center" }

// The voices' option keys, in enum Voice's order (the NSF's Disk System has none)
static const char* const voiceKeys[VOICE_FDS] = {
	"vrc6_pulse1",
	"vrc6_pulse2",
	"vrc6_saw",
	"vrc7_1",
	"vrc7_2",
	"vrc7_3",
	"vrc7_4",
	"vrc7_5",
	"vrc7_6",
	"5b_a",
	"5b_b",
	"5b_c",
	"n163_1",
	"n163_2",
	"n163_3",
	"n163_4",
	"n163_5",
	"n163_6",
	"n163_7",
	"n163_8",
	"mmc5_pulse1",
	"mmc5_pulse2",
	"mmc5_pcm",
};

// A cart sound chip voice's switch under Channel Selection, shown only for its chip
#define CHANNEL_OPTION(key, name) \
	{ "arq_nes_channel_" key, name, NULL, NULL, NULL, "advanced", CHANNEL_VALUES, "On" }
#define SHOWN_VALUES { { "Shown", NULL }, { "Hidden", NULL }, { NULL, NULL } }
#define CHANNEL_VALUES { { "On", NULL }, { "Off", NULL }, { NULL, NULL } }

#define VOLUME_VALUES { { "0%", NULL }, { "10%", NULL }, { "20%", NULL }, { "30%", NULL }, { "40%", NULL }, { "50%", NULL }, \
	{ "60%", NULL }, { "70%", NULL }, { "80%", NULL }, { "90%", NULL }, { "100%", NULL }, { NULL, NULL } }
#define PAN_VALUES { { "Left", NULL }, { "75% left", NULL }, { "50% left", NULL }, { "25% left", NULL }, { "Center", NULL }, \
	{ "25% right", NULL }, { "50% right", NULL }, { "75% right", NULL }, { "Right", NULL }, { NULL, NULL } }

static struct OptionChoice volumeChoices[] = {
	{ "0%", 0 }, { "10%", 10 }, { "20%", 20 }, { "30%", 30 }, { "40%", 40 }, { "50%", 50 },
	{ "60%", 60 }, { "70%", 70 }, { "80%", 80 }, { "90%", 90 }, { "100%", 100 },
};

static struct OptionChoice panChoices[] = {
	{ "Left", -100 }, { "75% left", -75 }, { "50% left", -50 }, { "25% left", -25 }, { "Center", 0 },
	{ "25% right", 25 }, { "50% right", 50 }, { "75% right", 75 }, { "Right", 100 },
};

static struct OptionChoice vsPpuChoices[] = {
	{ "Auto", -1 }, { "RP2C03", 0 }, { "RP2C04-0001", 2 }, { "RP2C04-0002", 3 }, { "RP2C04-0003", 4 }, { "RP2C04-0004", 5 },
	{ "RC2C05-01", 8 }, { "RC2C05-02", 9 }, { "RC2C05-03", 10 }, { "RC2C05-04", 11 }, { "RC2C05-05", 12 },
};

static struct OptionChoice spriteChoices[] = {
	{ "8 per line", 0 },
	{ "No limit", 1 },
};

static struct OptionChoice aspectChoices[] = {
	{ "4:3", ASPECT_TV },
	{ "8:7 PAR", ASPECT_PAR },
	{ "1:1", ASPECT_SQUARE },
};

static struct OptionChoice cropChoices[] = {
	{ "0", 0 },
	{ "4", 4 },
	{ "8", 8 },
	{ "12", 12 },
	{ "16", 16 },
};

// Keys and values match saved configurations; labels are what the menu shows. showOptions hides
// the options that do nothing for the game loaded or with the others' values. The sections and
// their order are Arqulators' (docs/OPTIONS.md), the same in every arq emulator.
static struct retro_core_option_v2_definition optionDefinitions[] = {
	{ "arq_nes_region", "Region", NULL, "The console the game runs on. Auto reads it from the game's header.", NULL, "system",
		{ { "Auto", NULL }, { "NTSC", NULL }, { "PAL", NULL }, { "Dendy", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_nes_ppu", "PPU Accuracy", NULL,
		"Fast draws everything games show, skipping timing details no known game relies on. Balanced "
		"runs the picture chip dot by dot as the hardware does and passes every accuracy test, at under "
		"twice Fast's cost. Exact models it cycle for cycle, many times slower: for desktops. Takes "
		"effect when a game is loaded.",
		NULL, "system", { { "Fast", NULL }, { "Balanced", NULL }, { "Exact", NULL }, { NULL, NULL } }, "Fast" },
	{ "arq_nes_overclock", "Overclock", NULL,
		"Extra CPU time each frame, which removes most slowdown without changing game speed. It's added "
		"either between frames or right after the picture is drawn. A few games misbehave; for those, "
		"try the other one.",
		NULL, "system", { { "Off", NULL }, { "2x (vblank)", "2x (between frames)" }, { "3x (vblank)", "3x (between frames)" },
		{ "4x (vblank)", "4x (between frames)" }, { "2x (after the picture)", NULL }, { "3x (after the picture)", NULL },
		{ NULL, NULL } }, "Off" },
	{ "arq_nes_power_ram", "Power-On RAM", NULL,
		"What the console's RAM holds when it's switched on. Real consoles differ, and a few games only "
		"start with some of these; Mostly $00 suits all that are known. Takes effect when a game is loaded.",
		NULL, "system", { { "Mostly $00", NULL }, { "All $FF", NULL }, { "Runs of $00 and $FF", NULL }, { "All $00", NULL }, { NULL, NULL } }, "Mostly $00" },
	{ "arq_nes_emulator_rules", "Emulator Compatibility", NULL,
		"For translations and hacks made to run on emulators, which a real cartridge wouldn't start: "
		"power-on RAM is all $00, and a Nanjing board's banks aren't swapped. Auto turns it on for the games known to "
		"need it. Takes effect when a game is loaded.",
		NULL, "system", { { "Auto", NULL }, { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_nes_vs_ppu", "PPU", NULL, "The board's PPU, which sets its colors. Auto follows an NES 2.0 header, or the RP2C03.",
		NULL, "system_vs", { { "Auto", NULL }, { "RP2C03", NULL }, { "RP2C04-0001", NULL }, { "RP2C04-0002", NULL }, { "RP2C04-0003", NULL },
		{ "RP2C04-0004", NULL }, { "RC2C05-01", NULL }, { "RC2C05-02", NULL }, { "RC2C05-03", NULL }, { "RC2C05-04", NULL },
		{ "RC2C05-05", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_nes_vs_swap", "Swap Controllers", NULL,
		"Some cabinets wire player 1 to the second port. Auto follows an NES 2.0 header.",
		NULL, "system_vs", { { "Auto", NULL }, { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_nes_vs_dip1", "DIP Switch 1", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip2", "DIP Switch 2", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip3", "DIP Switch 3", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip4", "DIP Switch 4", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip5", "DIP Switch 5", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip6", "DIP Switch 6", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip7", "DIP Switch 7", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip8", "DIP Switch 8", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_screens", "DualSystem Screens", NULL,
		"A DualSystem cabinet's two screens side by side, or one of them.",
		NULL, "system_vs", { { "Both", NULL }, { "Main board", NULL }, { "Second board", NULL }, { NULL, NULL } }, "Both" },
	{ "arq_nes_vs_dip9", "Second Board DIP Switch 1", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip10", "Second Board DIP Switch 2", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip11", "Second Board DIP Switch 3", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip12", "Second Board DIP Switch 4", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip13", "Second Board DIP Switch 5", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip14", "Second Board DIP Switch 6", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip15", "Second Board DIP Switch 7", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_vs_dip16", "Second Board DIP Switch 8", NULL, NULL, NULL, "system_vs", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_palette", "Palette", NULL,
		"The colors. arqNES NTSC decodes the console's video signal; the others are measured or tuned. "
		"Custom loads nes.pal (or custom.pal) from the system folder.",
		NULL, "video", { { NULL, NULL } }, "arqNES NTSC" },
	{ "arq_nes_filter", "NTSC/PAL Filter", NULL,
		"The picture as a TV decoded it: Composite, with its color fringes and blended dithering, or the "
		"sharper S-Video. It makes its own colors. Takes more CPU time. Not used on arcade boards, whose "
		"PPU outputs RGB.",
		NULL, "video", { { "Off", NULL }, { "Composite", NULL }, { "S-Video", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_scanlines", "Scanlines", NULL,
		"Dark rows between the filtered picture's lines, as a CRT's beam left them. Best with integer scaling "
		"or a smooth filter in the frontend.",
		NULL, "video", { { "Off", NULL }, { "Light", NULL }, { "Medium", NULL }, { "Dark", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_sprite_limit", "Sprite Limit", NULL,
		"The console shows 8 sprites on a line, which games turn into flicker. No limit shows them all; "
		"games still see the console's limit.",
		NULL, "video", { { "8 per line", NULL }, { "No limit", NULL }, { NULL, NULL } }, "8 per line" },
	{ "arq_nes_aspect", "Aspect Ratio", NULL,
		"4:3 as a TV showed it, the console's own pixel shape (8:7, about 11:8 on PAL), or square pixels.",
		NULL, "video", { { "4:3", NULL }, { "8:7 PAR", "Console pixels (8:7)" }, { "1:1", "Square pixels" }, { NULL, NULL } }, "4:3" },
	{ "arq_nes_crop_vertical", "Crop Top and Bottom", NULL,
		"Pixels hidden at the top and bottom, as a TV's overscan hid them.",
		NULL, "video", { { "0", NULL }, { "4", NULL }, { "8", NULL }, { "12", NULL }, { "16", NULL }, { NULL, NULL } }, "8" },
	{ "arq_nes_lcd_shrink", "Shrink to Handheld Screen", NULL,
		"A plug-and-play handheld shows a picture drawn for a TV shrunk to its small screen, dropping rows "
		"and columns. Off shows the whole picture.",
		NULL, "video", { { "On", NULL }, { "Off", NULL }, { NULL, NULL } }, "On" },
	{ "arq_nes_crop_horizontal", "Crop Sides", NULL,
		"Pixels hidden at the left and right edges.",
		NULL, "video", { { "0", NULL }, { "4", NULL }, { "8", NULL }, { "12", NULL }, { "16", NULL }, { NULL, NULL } }, "0" },
	{ "arq_nes_console_sound", "Console Sound", NULL,
		"The filters after the sound chip. NES: a high-pass at 90 Hz and a low-pass at 14 kHz. Famicom: a "
		"high-pass at 37 Hz only, with more bass and treble.",
		NULL, "audio", { { "NES", NULL }, { "Famicom", NULL }, { NULL, NULL } }, "NES" },
	{ "arq_nes_volume_pulse1", "Pulse 1 Volume", NULL, NULL, NULL, "audio", VOLUME_VALUES, "100%" },
	{ "arq_nes_pan_pulse1", "Pulse 1 Position", NULL, NULL, NULL, "audio", PAN_VALUES, "Center" },
	{ "arq_nes_volume_pulse2", "Pulse 2 Volume", NULL, NULL, NULL, "audio", VOLUME_VALUES, "100%" },
	{ "arq_nes_pan_pulse2", "Pulse 2 Position", NULL, NULL, NULL, "audio", PAN_VALUES, "Center" },
	{ "arq_nes_volume_triangle", "Triangle Volume", NULL, NULL, NULL, "audio", VOLUME_VALUES, "100%" },
	{ "arq_nes_pan_triangle", "Triangle Position", NULL, NULL, NULL, "audio", PAN_VALUES, "Center" },
	{ "arq_nes_volume_noise", "Noise Volume", NULL, NULL, NULL, "audio", VOLUME_VALUES, "100%" },
	{ "arq_nes_pan_noise", "Noise Position", NULL, NULL, NULL, "audio", PAN_VALUES, "Center" },
	{ "arq_nes_volume_dmc", "DMC (Samples) Volume", NULL, NULL, NULL, "audio", VOLUME_VALUES, "100%" },
	{ "arq_nes_pan_dmc", "DMC (Samples) Position", NULL, NULL, NULL, "audio", PAN_VALUES, "Center" },
	{ "arq_nes_volume_cart", "Cart Sound Volume", NULL,
		"The sound chip in the cart or the Disk System.", NULL, "audio", VOLUME_VALUES, "100%" },
	{ "arq_nes_pan_cart", "Cart Sound Position", NULL, NULL, NULL, "audio", PAN_VALUES, "Center" },
	// Each voice of the cart's sound chip (enum Voice's order), shown only for its chip
	VOICE_OPTION("vrc6_pulse1", "VRC6 Pulse 1"),
	VOICE_OPTION("vrc6_pulse2", "VRC6 Pulse 2"),
	VOICE_OPTION("vrc6_saw", "VRC6 Sawtooth"),
	VOICE_OPTION("vrc7_1", "VRC7 FM 1"),
	VOICE_OPTION("vrc7_2", "VRC7 FM 2"),
	VOICE_OPTION("vrc7_3", "VRC7 FM 3"),
	VOICE_OPTION("vrc7_4", "VRC7 FM 4"),
	VOICE_OPTION("vrc7_5", "VRC7 FM 5"),
	VOICE_OPTION("vrc7_6", "VRC7 FM 6"),
	VOICE_OPTION("5b_a", "Sunsoft 5B Square A"),
	VOICE_OPTION("5b_b", "Sunsoft 5B Square B"),
	VOICE_OPTION("5b_c", "Sunsoft 5B Square C"),
	VOICE_OPTION("n163_1", "Namco 163 Wave 1"),
	VOICE_OPTION("n163_2", "Namco 163 Wave 2"),
	VOICE_OPTION("n163_3", "Namco 163 Wave 3"),
	VOICE_OPTION("n163_4", "Namco 163 Wave 4"),
	VOICE_OPTION("n163_5", "Namco 163 Wave 5"),
	VOICE_OPTION("n163_6", "Namco 163 Wave 6"),
	VOICE_OPTION("n163_7", "Namco 163 Wave 7"),
	VOICE_OPTION("n163_8", "Namco 163 Wave 8"),
	VOICE_OPTION("mmc5_pulse1", "MMC5 Pulse 1"),
	VOICE_OPTION("mmc5_pulse2", "MMC5 Pulse 2"),
	VOICE_OPTION("mmc5_pcm", "MMC5 PCM (Samples)"),
	{ "arq_nes_four_players", "4 Players", NULL,
		"Players 3 and 4 through the NES Four Score or the Famicom's adapter. Auto follows an NES 2.0 header.",
		NULL, "input", { { "Auto", NULL }, { "Off", NULL }, { "Four Score", NULL }, { "Famicom adapter", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_nes_expansion", "Famicom Expansion Port", NULL,
		"The paddle follows the mouse, the Power Pad takes controller 1's buttons, and the Famicom "
		"keyboard takes your keyboard (turn on Game Focus). The rest came with single games; the README "
		"has their controls. Auto follows an NES 2.0 header.",
		NULL, "input", { { "Auto", NULL }, { "None", NULL }, { "Paddle", NULL }, { "Power Pad", NULL },
		{ "Keyboard", NULL }, { "Subor Keyboard", NULL }, { "Hyper Shot", NULL }, { "Punching Bag", NULL },
		{ "Party Tap", NULL }, { "Pachinko Dial", NULL }, { "Mahjong Panel", NULL }, { "Drawing Tablet", NULL },
		{ "Motorcycle", NULL }, { "Barcode Battler", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_nes_osk", "On-Screen Keyboard", NULL,
		"L3 (R3 in a Disk System game) opens the game's keyboard or mahjong panel over the picture. Each stick moves over "
		"half of it and L2 and R2 type, or the D-pad and A. Y holds a key down, X deletes, Start enters, and L and R "
		"change pages. On a touch screen, touch the keys.",
		NULL, "input", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "On" },
	{ "arq_nes_osk_thumbs", "Two-Thumb Typing", NULL,
		"How two thumbs type on the on-screen keyboard. Buttons, for a controller without sticks: the D-pad moves over the "
		"left half and A, B, X and Y over the right, and L and R type.",
		NULL, "input", { { "Sticks", NULL }, { "Buttons", NULL }, { NULL, NULL } }, "Sticks" },
	{ "arq_nes_osk_type", "Keyboard Typing Buttons", NULL,
		"Which buttons press the on-screen keyboard's highlighted keys. Auto is L2 and R2 with sticks, and L and R with "
		"Two-Thumb Typing on Buttons. The other two then do what these did.",
		NULL, "input", { { "auto", "Auto" }, { "l_r", "L and R" }, { "l2_r2", "L2 and R2" }, { NULL, NULL } }, "auto" },
	{ "arq_nes_osk_opacity", "Keyboard Opacity", NULL,
		"How much of the picture the on-screen keyboard's keys hide.",
		NULL, "input", { OSK_OPACITY_VALUES, { NULL, NULL } }, "50" },
	{ "arq_nes_osk_place", "Keyboard Position", NULL,
		"Where on the picture the on-screen keyboard opens. R3, or a touch on the arrow in its corner, moves it to the other "
		"end. A mahjong panel opens at the top, as the player's tiles are at the bottom.",
		NULL, "input", { { "bottom", "Bottom" }, { "top", "Top" }, { NULL, NULL } }, "bottom" },
	{ "arq_nes_turbo_period", "Turbo Button Period", NULL,
		"Frames per press while a turbo button is held: X for A, Y for B.",
		NULL, "input", { { NULL, NULL } }, "4" },
	{ "arq_nes_opposing", "Allow Opposing Directions", NULL,
		"Left and right (or up and down) held together, which a real pad can't do. A few games glitch.",
		NULL, "input", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_left_stick_dpad", "Left Stick as D-Pad", NULL, "The left stick presses the D-pad too. Off: the game ignores the left stick.",
		NULL, "input", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "On" },
	{ "arq_nes_zapper_aim", "Zapper Input", "Aim With",
		"Right stick: the stick moves the crosshair, or points it where the stick points; R fires, L "
		"shoots off the screen, R3 centers. Light gun: a light gun or the mouse pointer aims. Mouse: the "
		"mouse moves a crosshair; the left button fires, the right shoots off the screen. Touching the "
		"screen always aims and fires.",
		NULL, "input_guns", { { "Right stick (pan)", "Right stick (moves)" }, { "Right stick (absolute)", "Right stick (points)" },
		{ "Light gun", NULL }, { "Mouse", NULL }, { NULL, NULL } }, "Right stick (pan)" },
	{ "arq_nes_zapper_sensitivity", "Zapper Sensitivity", "Sensitivity",
		"How fast the crosshair moves. Holding L2 aims finer the further it's pulled.",
		NULL, "input_guns", { { "25%", NULL }, { "50%", NULL }, { "75%", NULL }, { "100%", NULL }, { "150%", NULL },
		{ "200%", NULL }, { "300%", NULL }, { NULL, NULL } }, "100%" },
	{ "arq_nes_stick_invert", "Zapper Stick Invert", "Stick Invert",
		"Turns the right stick's aim around, side to side, up and down, or both.",
		NULL, "input_guns", { { "Off", NULL }, { "Horizontal", NULL }, { "Vertical", NULL }, { "Both", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_motion_sensor", "Zapper Motion", "Motion",
		"The device's motion moves the crosshair from where the right stick aims it: turning it with the "
		"gyroscope, or tilting it with the accelerometer. R3 takes how the device is held as the middle.",
		NULL, "input_guns", { { "Off", NULL }, { "Gyroscope", NULL }, { "Accelerometer", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_motion_range", "Zapper Motion Range", "Motion Range",
		"How far the motion moves the crosshair: the whole screen, to aim by motion alone, or a quarter of "
		"it either way, for fine aim on top of the stick.",
		NULL, "input_guns", { { "Whole screen", NULL }, { "Fine", NULL }, { NULL, NULL } }, "Whole screen" },
	{ "arq_nes_motion_sensitivity", "Zapper Motion Sensitivity", "Motion Sensitivity",
		"How far the device turns or tilts to move the crosshair all the way: about 20° at 100%, less the "
		"higher it is.",
		NULL, "input_guns", { { "25%", NULL }, { "50%", NULL }, { "75%", NULL }, { "100%", NULL }, { "150%", NULL },
		{ "200%", NULL }, { "300%", NULL }, { NULL, NULL } }, "100%" },
	{ "arq_nes_motion_invert", "Zapper Motion Invert", "Motion Invert",
		"Turns the motion's aim around, side to side, up and down, or both, for a sensor that reads one "
		"way backwards or to taste.",
		NULL, "input_guns", { { "Off", NULL }, { "Horizontal", NULL }, { "Vertical", NULL }, { "Both", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_motion_rotation", "Zapper Motion Sensor Rotation", "Motion Sensor Rotation",
		"Turns the motion sensor to match the screen if aiming goes the wrong way. Usually 0° in the "
		"standalone app, often 90° in RetroArch.",
		NULL, "input_guns", { { "0", "0°" }, { "90", "90°" }, { "180", "180°" }, { "270", "270°" }, { NULL, NULL } }, "0" },
	{ "arq_nes_fds_fast", "Disk System Fast Loading", NULL,
		"Runs up to 16 times as fast while the disk drive reads or writes, without its sound.",
		NULL, "media", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_fds_sides", "Disk Side Changes", NULL,
		"Auto turns the disk over when the game asks for the other side. Manual leaves it to you, as on the "
		"console: L3 takes the disk out, and L3 again puts the next side in. L3 works on Auto too.",
		NULL, "media", { { "Auto", NULL }, { "Manual", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_nes_game_genie", "Game Genie", NULL,
		"Plugs in the Game Genie, so its code screen comes before the game. Needs [BIOS] Game Genie (USA, "
		"Europe) (Unl).unh or gamegenie.nes in the system (BIOS) folder. Cheat Code 1-3 list RetroArch's "
		"cheats for the game. Changing it restarts the console.",
		NULL, "media", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_par_game", "Game on Top", NULL,
		"With a Pro Action Replay or Game Genie loaded as the game: the game plugged into it, from the same "
		"folder (most recently played first). Changing it restarts the console.",
		NULL, "media", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_nes_cart_code_1", "Cheat Code 1", NULL,
		"One of RetroArch's cheats for the game, entered into the cheat cartridge as if typed on its "
		"screen: up to 3 codes on the Game Genie, 5 on the Pro Action Replay. Kept for each game. Changing "
		"it restarts the console.", NULL, "media", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_nes_cart_code_2", "Cheat Code 2", NULL,
		NULL, NULL, "media", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_nes_cart_code_3", "Cheat Code 3", NULL,
		NULL, NULL, "media", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_nes_cart_code_4", "Cheat Code 4", NULL,
		NULL, NULL, "media", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_nes_cart_code_5", "Cheat Code 5", NULL,
		NULL, NULL, "media", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_nes_jumper", "Cart Jumper", NULL,
		"The cart's solder pads or DIP switches, which pick its menu, games, language or timing. Auto uses "
		"the setting known for the dump. Changing it restarts the console.",
		NULL, "media", { { "Auto", NULL }, { "0", NULL }, { "1", NULL }, { "2", NULL }, { "3", NULL }, { "4", NULL }, { "5", NULL }, { "6", NULL }, { "7", NULL }, { "8", NULL }, { "9", NULL }, { "10", NULL }, { "11", NULL }, { "12", NULL }, { "13", NULL }, { "14", NULL }, { "15", NULL }, { "16", NULL }, { "17", NULL }, { "18", NULL }, { "19", NULL }, { "20", NULL }, { "21", NULL }, { "22", NULL }, { "23", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_nes_power_alignment", "Power-On Alignment", NULL,
		"How the PPU's clock lines up with the CPU's when an NTSC console is switched on, which differs from one "
		"power-on to the next. With Standard a few games now and then draw one line wrong, as they do on a console; "
		"Alternate clears it in some of them, and can bring it out in others. Takes effect when a game is loaded; a state keeps the "
		"alignment it was saved with. In netplay, both sides need the same.",
		NULL, "advanced", { { "Standard", NULL }, { "Alternate", NULL }, { NULL, NULL } }, "Standard" },
	{ "arq_nes_layer_selection", "Layer Selection", NULL,
		"Shows switches below that hide the background or sprites, to see one on its own: for ripping "
		"graphics or a closer look. Only the picture changes; the game plays on the same, so netplay, "
		"run-ahead and states aren't affected. Off shows everything.",
		NULL, "advanced", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_layer_background", "Background", NULL,
		"The scrolling background. Hidden, the backdrop color shows, and sprites drawn behind the "
		"background come to the front.", NULL, "advanced", SHOWN_VALUES, "Shown" },
	{ "arq_nes_layer_sprites_front", "Sprites in Front", NULL,
		"Sprites drawn over the background: characters, enemies, shots.", NULL, "advanced", SHOWN_VALUES, "Shown" },
	{ "arq_nes_layer_sprites_behind", "Sprites Behind the Background", NULL,
		"Sprites a game puts behind the background, showing only where it's empty.", NULL, "advanced", SHOWN_VALUES, "Shown" },
	{ "arq_nes_channel_selection", "Channel Selection", NULL,
		"Shows a switch below for each channel, to hear one or a few on their own for ripping music or a "
		"closer listen; Off plays everything. Only the sound changes, so netplay, run-ahead and states aren't "
		"affected, and a channel switched off keeps its volume for when it's back on.",
		NULL, "advanced", { { "Off", NULL }, { "On", NULL }, { NULL, NULL } }, "Off" },
	{ "arq_nes_channel_pulse1", "Pulse 1", NULL, NULL, NULL, "advanced", CHANNEL_VALUES, "On" },
	{ "arq_nes_channel_pulse2", "Pulse 2", NULL, NULL, NULL, "advanced", CHANNEL_VALUES, "On" },
	{ "arq_nes_channel_triangle", "Triangle", NULL, NULL, NULL, "advanced", CHANNEL_VALUES, "On" },
	{ "arq_nes_channel_noise", "Noise", NULL, NULL, NULL, "advanced", CHANNEL_VALUES, "On" },
	{ "arq_nes_channel_dmc", "DMC (Samples)", NULL, NULL, NULL, "advanced", CHANNEL_VALUES, "On" },
	{ "arq_nes_channel_cart", "Cart Sound", NULL, "The sound chip in the cart or the Disk System, all of it.",
		NULL, "advanced", CHANNEL_VALUES, "On" },
	CHANNEL_OPTION("vrc6_pulse1", "VRC6 Pulse 1"),
	CHANNEL_OPTION("vrc6_pulse2", "VRC6 Pulse 2"),
	CHANNEL_OPTION("vrc6_saw", "VRC6 Sawtooth"),
	CHANNEL_OPTION("vrc7_1", "VRC7 FM 1"),
	CHANNEL_OPTION("vrc7_2", "VRC7 FM 2"),
	CHANNEL_OPTION("vrc7_3", "VRC7 FM 3"),
	CHANNEL_OPTION("vrc7_4", "VRC7 FM 4"),
	CHANNEL_OPTION("vrc7_5", "VRC7 FM 5"),
	CHANNEL_OPTION("vrc7_6", "VRC7 FM 6"),
	CHANNEL_OPTION("5b_a", "Sunsoft 5B Square A"),
	CHANNEL_OPTION("5b_b", "Sunsoft 5B Square B"),
	CHANNEL_OPTION("5b_c", "Sunsoft 5B Square C"),
	CHANNEL_OPTION("n163_1", "Namco 163 Wave 1"),
	CHANNEL_OPTION("n163_2", "Namco 163 Wave 2"),
	CHANNEL_OPTION("n163_3", "Namco 163 Wave 3"),
	CHANNEL_OPTION("n163_4", "Namco 163 Wave 4"),
	CHANNEL_OPTION("n163_5", "Namco 163 Wave 5"),
	CHANNEL_OPTION("n163_6", "Namco 163 Wave 6"),
	CHANNEL_OPTION("n163_7", "Namco 163 Wave 7"),
	CHANNEL_OPTION("n163_8", "Namco 163 Wave 8"),
	CHANNEL_OPTION("mmc5_pulse1", "MMC5 Pulse 1"),
	CHANNEL_OPTION("mmc5_pulse2", "MMC5 Pulse 2"),
	CHANNEL_OPTION("mmc5_pcm", "MMC5 PCM (Samples)"),
	{ NULL, NULL, NULL, NULL, NULL, NULL, { { NULL, NULL } }, NULL },
};

static struct retro_core_option_v2_category categories[] = {
	// A section's groups (section_name) follow it: the standalone frontend shows them on the section's
	// page, under their names, and RetroArch as entries of their own.
	{ "system", "System", "The console's region, how exactly its picture chip runs, and overclocking." },
	{ "system_vs", "System: VS. System", "The arcade board's PPU, controller wiring and DIP switches (what each game's switches do is in its manual or MAME's notes). Select puts in a coin, controller 1's L3 is the service button. MAME's multigame cabinets, hotel boxes and store displays have their DIP switches here too, and take a coin (or the next game) with L3. A DualSystem's second board takes controllers 3 and 4 (controller 3's L3 for its service button)." },
	{ "video", "Video", "Colors, the TV filter, sprites, and the picture's shape and edges." },
	{ "audio", "Audio", "Each channel's volume and where it sits between the speakers (the console mixes in mono)." },
	{ "input", "Input", "Extra players, the expansion port, turbo and the D-pad." },
	{ "input_guns", "Input: Light Guns and Mice", "How the Zapper aims: the stick, a light gun, the mouse or the device's motion. Shown when a Zapper is plugged in." },
	{ "media", "Media and Saves", "The Disk System's loading, cheat cartridges, and a cart's jumpers." },
	{ "advanced", "Advanced", "How the console's clocks line up at power-on, and switches to hide picture layers and mute sound channels, for ripping graphics and music." },
	{ NULL, NULL, NULL },
};

static struct retro_core_options_v2 options = { categories, optionDefinitions };

static void checkOptions(void);
static bool showOptions(void);
static void swapDisk(void);

// The picture: its shape and how much of the edges is cropped
static int aspect, cropVertical, cropHorizontal, filter, scanlines = 256;
// A handheld's LCD window, from the top left, in place of the crop (width 0 for none)
static int lcdWidth, lcdHeight;
static bool lcdShrink;
// What a MAME set needs beyond its image
static struct ArcadeSetup arcadeSetup;

enum { SCREENS_BOTH, SCREENS_MAIN, SCREENS_SECOND };
static int screens;

static struct OptionChoice screenChoices[] = {
	{ "Both", SCREENS_BOTH },
	{ "Main board", SCREENS_MAIN },
	{ "Second board", SCREENS_SECOND },
};

// Applied at once: the line count follows the region (262 lines NTSC, 312 PAL and Dendy)
static void readSpeedOptions(void) {
	int overclock = optionChoice(environ_cb, "arq_nes_overclock", overclockChoices, 6, 0);
	int frames = overclock < 0 ? -overclock : overclock;
	nes.overclockLines = frames * (nes.region == REGION_NTSC ? 262 : 312);
	nes.overclockPostRender = overclock < 0;
	nes.noSpriteLimit = optionChoice(environ_cb, "arq_nes_sprite_limit", spriteChoices, 2, 0);
}

// Under Channel Selection, whether a channel or voice (its key) is switched off
static bool muted(const char* key) {
	char option[48];
	snprintf(option, sizeof(option), "arq_nes_channel_%s", key);
	return optionIs(environ_cb, "arq_nes_channel_selection", "On") && optionIs(environ_cb, option, "Off");
}

// A side's gain falls as the channel moves to the other side
static void readSoundOptions(void) {
	static const char* keys[MIX_CHANNELS] = { "pulse1", "pulse2", "triangle", "noise", "dmc", "cart" };
	nes.consoleSound = sub.consoleSound =
		optionIs(environ_cb, "arq_nes_console_sound", "Famicom") ? CONSOLE_SOUND_FAMICOM : CONSOLE_SOUND_NES;
	nes.mixer.custom = false;
	for (int c = 0; c < MIX_CHANNELS; c++) {
		char key[32];
		snprintf(key, sizeof(key), "arq_nes_volume_%s", keys[c]);
		int volume = muted(keys[c]) ? 0 : optionChoice(environ_cb, key, volumeChoices, 11, 100);
		snprintf(key, sizeof(key), "arq_nes_pan_%s", keys[c]);
		int pan = optionChoice(environ_cb, key, panChoices, 9, 0);
		nes.mixer.gain[c][0] = volume / 100.0f * (pan > 0 ? 1 - pan / 100.0f : 1);
		nes.mixer.gain[c][1] = volume / 100.0f * (pan < 0 ? 1 + pan / 100.0f : 1);
		nes.mixer.custom |= volume != 100 || pan != 0;
	}
	// Each cart voice's, on top of the cart's
	float voiceGains[VOICES][2];
	bool voicesCustom = false;
	for (int v = 0; v < VOICES; v++) {
		int volume = 100, pan = 0;
		if (v < VOICE_FDS) {
			char key[48];
			snprintf(key, sizeof(key), "arq_nes_volume_%s", voiceKeys[v]);
			volume = muted(voiceKeys[v]) ? 0 : optionChoice(environ_cb, key, volumeChoices, 11, 100);
			snprintf(key, sizeof(key), "arq_nes_pan_%s", voiceKeys[v]);
			pan = optionChoice(environ_cb, key, panChoices, 9, 0);
		}
		voiceGains[v][0] = volume / 100.0f * (pan > 0 ? 1 - pan / 100.0f : 1);
		voiceGains[v][1] = volume / 100.0f * (pan < 0 ? 1 + pan / 100.0f : 1);
		voicesCustom |= volume != 100 || pan != 0;
	}
	apuSetVoiceGains(voiceGains, voicesCustom);
	nes.mixer.custom |= voicesCustom;
	nes.apu.stereo = nes.mixer.custom;
	nes.apu.mixDirty = true;
}

static void readVideoOptions(void) {
	aspect = optionChoice(environ_cb, "arq_nes_aspect", aspectChoices, 3, ASPECT_TV);
	cropVertical = optionChoice(environ_cb, "arq_nes_crop_vertical", cropChoices, 5, 8);
	cropHorizontal = optionChoice(environ_cb, "arq_nes_crop_horizontal", cropChoices, 5, 0);
	lcdShrink = optionChoice(environ_cb, "arq_nes_lcd_shrink", onOffChoices, 2, 1);
	filter = nes.cart.vs || nes.cart.playchoice ? COMPOSITE_OFF : optionChoice(environ_cb, "arq_nes_filter", filterChoices, 3, COMPOSITE_OFF);
	scanlines = optionChoice(environ_cb, "arq_nes_scanlines", scanlineChoices, 4, 256);
	screens = optionChoice(environ_cb, "arq_nes_vs_screens", screenChoices, 3, SCREENS_BOTH);
	bool const layers = optionIs(environ_cb, "arq_nes_layer_selection", "On");
	nesHiddenLayers = !layers ? 0 :
		(optionIs(environ_cb, "arq_nes_layer_background", "Hidden") ? LAYER_BACKGROUND : 0) |
		(optionIs(environ_cb, "arq_nes_layer_sprites_front", "Hidden") ? LAYER_SPRITES_FRONT : 0) |
		(optionIs(environ_cb, "arq_nes_layer_sprites_behind", "Hidden") ? LAYER_SPRITES_BEHIND : 0);
}

// The part of the picture shown: the crop's, or the LCD window. A window taller than wide is a
// landscape panel the handheld fills a quarter turn round, so it's shown turned back, as is the whole
// picture of a handheld that draws all of it that way.
static bool lcdTurned(void) {
	return !filter && (lcdWidth ? lcdHeight > lcdWidth : arcadeSetup.controls == ARCADE_TURNED);
}

static void shownArea(int* left, int* top, int* width, int* height) {
	*left = lcdWidth ? 0 : cropHorizontal;
	*top = lcdWidth ? 0 : cropVertical;
	int const w = lcdWidth ? lcdWidth : NES_WIDTH - 2 * cropHorizontal;
	int const h = lcdWidth ? lcdHeight : NES_HEIGHT - 2 * cropVertical;
	*width = lcdTurned() ? h : w;
	*height = lcdTurned() ? w : h;
}

static void geometry(struct retro_game_geometry* g) {
	int left, top, shownWidth, shownHeight;
	shownArea(&left, &top, &shownWidth, &shownHeight);
	unsigned width = (unsigned) shownWidth, height = (unsigned) shownHeight;
	// NTSC pixels are 8:7; PAL's are 2950000:2128137
	float pixel = nes.region == REGION_NTSC ? 8.0f / 7.0f : 2950000.0f / 2128137.0f;
	unsigned count = nes.dual && screens == SCREENS_BOTH && nes.cart.vsHardware != 6 ? 2 : 1;
	g->base_width = (filter ? width * COMPOSITE_SCALE : width) * count;
	// The filtered picture has two rows to a line, the second for the scanline
	g->base_height = filter ? 2 * height : height;
	g->max_width = 2 * COMPOSITE_WIDTH;
	g->max_height = 2 * NES_HEIGHT;
	// A whole picture turned back is stretched over the handheld's 4:3 screen
	switch (lcdWidth ? ASPECT_SQUARE : lcdTurned() ? ASPECT_TV : aspect) {
	case ASPECT_PAR:
		g->aspect_ratio = width * pixel / height;
		break;
	case ASPECT_SQUARE:
		g->aspect_ratio = (float) width / height;
		break;
	default:
		// The TV's 4:3: what its overscan leaves, which the crop stands for, fills the screen
		g->aspect_ratio = 4.0f / 3.0f;
		break;
	}
	g->aspect_ratio *= count;
}

// Palettes from FCEUmm's set, and one loaded from the system folder (64 colors, or 512 with the
// emphasis combinations)
static const struct {
	const char* name;
	uint32_t rgb[64];
} palettes[] = {
#include "palettes.inc"
};

enum { PALETTE_NTSC = 0, PALETTE_CUSTOM = 1 + sizeof(palettes) / sizeof(palettes[0]) };

static uint32_t customPalette[512];
static int customColors;

static bool loadCustomPalette(void) {
	const char* dir = NULL;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) || !dir) {
		return false;
	}
	static const char* names[] = { "nes.pal", "custom.pal" };
	for (int i = 0; i < 2; i++) {
		char path[1024];
		snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
		FILE* f = fopen(path, "rb");
		if (!f) {
			continue;
		}
		uint8_t data[1536];
		size_t size = fread(data, 1, sizeof(data), f);
		fclose(f);
		if (size != 192 && size != 1536) {
			continue;
		}
		customColors = (int) size / 3;
		for (int c = 0; c < customColors; c++) {
			customPalette[c] = data[c * 3] << 16 | data[c * 3 + 1] << 8 | data[c * 3 + 2];
		}
		return true;
	}
	return false;
}

// A VT03's 12-bit colours: phase (hue), luma and chroma nibbles decoded as NewRisingSun's measurements
// of the chip have it, including the wrap-around of luma and chroma combinations past the signal's range
static void vtPalette(void) {
	static const uint8_t wrapped[16] = { 13, 7, 8, 9, 10, 11, 12, 1, 2, 3, 4, 5, 6, 0, 14, 15 };
	for (int c = 0; c < 0x1000; c++) {
		int phase = c & 15, luma = c >> 4 & 15, chroma = c >> 8 & 15;
		float shift = -11;
		if (luma < (chroma + 1) >> 1 || luma > 15 - (chroma >> 1)) {
			shift += phase == 12 ? 0 : -5;
			phase = wrapped[phase];
			chroma = 16 - chroma;
			luma = (luma - 8) & 15;
		}
		float y = (luma - 4) / 9.625f, saturation = chroma / 18.975f;
		float angle = ((phase - 2) * 30 + shift) * (float) M_PI / 180;
		float sat = phase == 0 || phase > 12 ? 0 : saturation;
		if (phase == 0) {
			y += saturation;
		} else if (phase == 13) {
			y -= saturation;
		} else if (phase >= 14) {
			y = 0;
		}
		float v = sinf(angle) * sat * 1.05f, u = cosf(angle) * sat * 1.05f;
		float rgb[3] = { y + 1.14f * v, y - 0.5807f * v - 0.394f * u, y + 2.029f * u };
		int r = (int) (31 * fminf(fmaxf(rgb[0], 0), 1) + 0.5f);
		int g = (int) (63 * fminf(fmaxf(rgb[1], 0), 1) + 0.5f);
		int b = (int) (31 * fminf(fmaxf(rgb[2], 0), 1) + 0.5f);
		palette565[0x1000 | c] = (uint16_t) (r << 11 | g << 5 | b);
	}
	for (int c = 0; c < 0x8000; c++) {
		int g = c >> 5 & 31;
		palette565[0x8000 | c] = (uint16_t) ((c >> 10) << 11 | (g << 1 | g >> 4) << 5 | (c & 31));
	}
}

// A color's signal, 12 half-clocks of it, decoded to RGB (Bisqwit's method). Each emphasis bit (red,
// green, blue) attenuates the half its own color isn't in; one attenuator serves all three, so bits
// that overlap dim no further. The blacks in columns $E and $F have no signal to dim.
static void decodeSignal(int entry, int emphasis, float rgb[3]) {
	static const float low[4] = { 0.350f, 0.518f, 0.962f, 1.550f };
	static const float high[4] = { 1.094f, 1.506f, 1.962f, 1.962f };
	static const int phases[3] = { 12, 4, 8 };
	const float black = 0.518f, white = 1.962f, hue = 4.25f, saturation = 1.15f;
	int color = entry & 15, level = (entry >> 4) & 3;
	float y = 0, i = 0, q = 0;
	for (int p = 0; p < 12 && color < 14; p++) {
		bool on = (color + p) % 12 < 6, dimmed = false;
		for (int c = 0; c < 3; c++) {
			dimmed |= (emphasis & (1 << c)) && (phases[c] + p) % 12 < 6;
		}
		float v = color == 0 ? high[level] : color == 13 ? low[level] : on ? high[level] : low[level];
		v = ((dimmed ? v * 0.816328f : v) - black) / (white - black);
		y += v / 12;
		i += v * cosf(3.14159265f * (p + hue) / 6) / 12;
		q += v * sinf(3.14159265f * (p + hue) / 6) / 12;
	}
	i *= saturation;
	q *= saturation;
	rgb[0] = y + 0.946882f * i + 0.623557f * q;
	rgb[1] = y - 0.274788f * i - 0.635691f * q;
	rgb[2] = y - 1.108545f * i + 1.709007f * q;
}

// The NTSC signal decoded, or a palette's colors, dimmed as much as the signal's light gray is
static void buildPalette(int which) {
	for (int entry = 0; entry < 512; entry++) {
		int color = entry & 15;
		float rgb[3] = { 0, 0, 0 };
		// PAL and Dendy PPUs have the red and green bits the other way round
		int emphasis = entry >> 6;
		if (nes.region != REGION_NTSC) {
			emphasis = (emphasis & 4) | (emphasis & 1) << 1 | (emphasis & 2) >> 1;
		}
		const uint32_t* table = which > PALETTE_NTSC && which < PALETTE_CUSTOM ? palettes[which - 1].rgb : NULL;
		if (which == PALETTE_CUSTOM && customColors) {
			table = customPalette;
		}
		if (nes.cart.vs || nes.cart.playchoice) {
			// The RGB PPUs' own colors; emphasis turns a channel fully on
			int ppu = nes.cart.vsPpu >= 2 && nes.cart.vsPpu <= 5 ? nes.cart.vsPpu - 1 : 0;
			uint16_t c = vsPalettes[ppu][entry & 0x3F];
			for (int i = 0; i < 3; i++) {
				rgb[i] = (entry & (0x40 << i)) ? 1 : ((c >> (6 - 3 * i)) & 7) / 7.0f;
			}
		} else if (table) {
			uint32_t c = table[customColors == 512 && table == customPalette ? entry : entry & 0x3F];
			rgb[0] = (c >> 16) / 255.0f;
			rgb[1] = ((c >> 8) & 0xFF) / 255.0f;
			rgb[2] = (c & 0xFF) / 255.0f;
			if (emphasis && color < 14 && !(table == customPalette && customColors == 512)) {
				float gray[3], dimmed[3];
				decodeSignal(0x10, 0, gray);
				decodeSignal(0x10, emphasis, dimmed);
				for (int i = 0; i < 3; i++) {
					rgb[i] *= fminf(dimmed[i] / gray[i], 1);
				}
			}
		} else {
			decodeSignal(entry & 0x3F, emphasis, rgb);
		}
		int r = (int) (31 * fminf(fmaxf(rgb[0], 0), 1) + 0.5f);
		int g = (int) (63 * fminf(fmaxf(rgb[1], 0), 1) + 0.5f);
		int b = (int) (31 * fminf(fmaxf(rgb[2], 0), 1) + 0.5f);
		palette565[entry] = r << 11 | g << 5 | b;
	}
	vtPalette();
#ifdef __aarch64__
	for (int entry = 0; entry < 512; entry++) {
		palette565Low[entry] = (uint8_t) palette565[entry];
		palette565High[entry] = palette565[entry] >> 8;
	}
#endif
}

static struct OptionChoice paletteChoices[PALETTE_CUSTOM + 1];

static int palette = -1, paletteRegion = -1, paletteVs = -1;

static void readPaletteOption(void) {
	int which = optionChoice(environ_cb, "arq_nes_palette", paletteChoices, PALETTE_CUSTOM + 1, PALETTE_NTSC);
	if (which == PALETTE_CUSTOM && !loadCustomPalette()) {
		struct retro_message message = { "arqNES: no nes.pal or custom.pal (192 or 1536 bytes) in the system folder", 300 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
		which = PALETTE_NTSC;
	}
	int vs = nes.cart.vs || nes.cart.playchoice ? nes.cart.vsPpu : -1;
	if (which != palette || (int) nes.region != paletteRegion || vs != paletteVs) {
		palette = which;
		paletteRegion = nes.region;
		paletteVs = vs;
		buildPalette(which);
	}
}

void retro_set_environment(retro_environment_t cb) {
	environ_cb = cb;
	for (struct retro_core_option_v2_definition* d = optionDefinitions; d->key; d++) {
		if (!strcmp(d->key, "arq_nes_turbo_period")) {
			static char periods[TURBO_MOST - TURBO_FEWEST + 1][4];
			static char labels[TURBO_MOST - TURBO_FEWEST + 1][12];
			d->values[0] = (struct retro_core_option_value) { "off", "Off" };
			for (int i = 0; i <= TURBO_MOST - TURBO_FEWEST; i++) {
				snprintf(periods[i], sizeof(periods[i]), "%d", TURBO_FEWEST + i);
				snprintf(labels[i], sizeof(labels[i]), "%d frames", TURBO_FEWEST + i);
				d->values[i + 1] = (struct retro_core_option_value) { periods[i], labels[i] };
			}
		}
	}
	// The palette option's values: ours, the table's, and the system folder's
	for (struct retro_core_option_v2_definition* d = optionDefinitions; d->key; d++) {
		if (!strcmp(d->key, "arq_nes_palette")) {
			paletteChoices[0] = (struct OptionChoice) { "arqNES NTSC", PALETTE_NTSC };
			for (int i = 1; i < PALETTE_CUSTOM; i++) {
				paletteChoices[i] = (struct OptionChoice) { palettes[i - 1].name, i };
			}
			paletteChoices[PALETTE_CUSTOM] = (struct OptionChoice) { "Custom", PALETTE_CUSTOM };
			for (int i = 0; i <= PALETTE_CUSTOM; i++) {
				d->values[i].value = paletteChoices[i].value;
				d->values[i].label = NULL;
			}
			d->values[PALETTE_CUSTOM + 1].value = NULL;
		}
	}
	for (struct retro_core_option_v2_definition* d = optionDefinitions; d->key; d++) {
		if (!strcmp(d->key, "arq_nes_par_game")) {
			parOption = d;
		}
		for (int i = 0; i < CART_SLOTS; i++) {
			char key[32];
			snprintf(key, sizeof(key), "arq_nes_cart_code_%d", i + 1);
			if (!strcmp(d->key, key)) {
				cartCodeOptions[i] = d;
			}
		}
	}
	// Without a game: the console with no cartridge (not the arcade core)
#ifdef ARQ_NES_ARCADE
	bool noGame = false;
#else
	bool noGame = true;
#endif
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &noGame);
#ifdef ARQ_NES_ARCADE
	// RetroArch 1.22.2 extracts archives despite block_extract unless asked for their path
	static const struct retro_system_content_info_override zips[] = { { "zip|7z", true, false }, { NULL, false, false } };
	cb(RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE, (void*) zips);
#endif
	// Auto, the frontend's default, plugs in what the game's header names
	static const struct retro_controller_description ports[] = {
		{ "Auto", RETRO_DEVICE_JOYPAD },
		{ "Controller", DEVICE_ID_PAD },
		{ "Zapper", DEVICE_ID_ZAPPER },
		{ "Paddle", DEVICE_ID_PADDLE },
		{ "Power Pad", DEVICE_ID_POWER_PAD },
		{ "Mouse", DEVICE_ID_MOUSE },
		{ "Subor Mouse", DEVICE_ID_SUBOR_MOUSE },
		{ "RacerMate Bike", DEVICE_ID_RACERMATE },
		{ "None", RETRO_DEVICE_NONE },
		// These two only work in the first port
		{ "U-Force", DEVICE_ID_U_FORCE },
		{ "Miracle Piano", DEVICE_ID_PIANO },
	};
	static const struct retro_controller_description pads[] = {
		{ "Controller", RETRO_DEVICE_JOYPAD },
	};
	static const struct retro_controller_info info[] = {
		{ ports, 11 }, { ports, 9 }, { pads, 1 }, { pads, 1 }, { NULL, 0 },
	};
	cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*) info);
	optionsGive(cb, &options);
	static struct retro_core_options_update_display_callback update = { showOptions };
	cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK, &update);
}

void retro_set_video_refresh(retro_video_refresh_t cb) {
	video_cb = cb;
}

void retro_set_audio_sample(retro_audio_sample_t cb) {
	(void) cb;
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
	audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb) {
	input_poll_cb = cb;
}

// What the game's controllers and guns read (input_state_cb): the frontend's, but controller 1 and any touch
// while the on-screen keyboard has them
static retro_input_state_t frontendInput;

static int16_t RETRO_CALLCONV gameInput(unsigned port, unsigned device, unsigned index, unsigned id) {
	if (oskTakesPad() && (device == RETRO_DEVICE_POINTER || device == RETRO_DEVICE_LIGHTGUN
		|| (!port && (device == RETRO_DEVICE_JOYPAD || device == RETRO_DEVICE_ANALOG)))) {
		return 0;
	}
	return frontendInput(port, device, index, id);
}

void retro_set_input_state(retro_input_state_t cb) {
	frontendInput = cb;
	input_state_cb = gameInput;
}

void retro_init(void) {
	buildPalette(PALETTE_NTSC);
}

void retro_deinit(void) {
}

unsigned retro_api_version(void) {
	return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info* info) {
	memset(info, 0, sizeof(*info));
	info->library_version = "1.10.1";
	info->need_fullpath = false;
#ifdef ARQ_NES_ARCADE
	// The arcade build takes archives unopened, so MAME's sets (and their parents') open here
	info->library_name = "arqNES Arcade";
	info->valid_extensions = "zip|7z|nes|fds|unf|unif|nsf";
	info->block_extract = true;
#else
	// RetroArch unpacks archives itself, so achievements identify the game inside; a frontend that
	// hands over a whole archive (an arcade set) still has it opened here
	info->library_name = "arqNES";
	info->valid_extensions = "nes|fds|unf|unif|nsf";
	info->block_extract = false;
#endif
}

void retro_get_system_av_info(struct retro_system_av_info* info) {
	memset(info, 0, sizeof(*info));
	geometry(&info->geometry);
	info->timing.fps = nes.region == REGION_NTSC ? 60.0988 : (nes.region == REGION_PAL ? 50.0070 : 50.0070);
	info->timing.sample_rate = 48000;
}

static uint8_t portDevice[2];
static bool portChosen[2];

// What's plugged into a port: the frontend's choice, or with Auto (RetroArch's default) or until it
// makes one (the standalone app never does), what an NES 2.0 header names: a Zapper (a VS. System's in
// the first; the Bandai Hyper Shot is one in the second), two, a Power Pad, a Taito paddle, a mouse or
// what one game was sold with.
static uint8_t portType(unsigned port) {
	if (portChosen[port] || !loaded || !nes.cart.nes2) {
		return portDevice[port];
	}
	switch (nes.cart.header[15] & 0x7F) {
	case 0x07: return port ? DEVICE_PAD : DEVICE_ZAPPER;
	case 0x08:
	case 0x0A: return port ? DEVICE_ZAPPER : DEVICE_PAD;
	case 0x09: return DEVICE_ZAPPER;
	case 0x0B:
	case 0x0C: return port ? DEVICE_POWER_PAD : DEVICE_PAD;
	case 0x0F: return port ? DEVICE_PADDLE : DEVICE_PAD;
	case 0x19: return port ? DEVICE_PAD : DEVICE_PIANO;
	case 0x28: return port ? DEVICE_PAD : DEVICE_SUBOR_MOUSE;
	case 0x29: return port ? DEVICE_PAD : DEVICE_MOUSE;
	case 0x2C: return port ? DEVICE_PAD : DEVICE_RACERMATE;
	case 0x2D: return port ? DEVICE_PAD : DEVICE_U_FORCE;
	case 0x36: return port ? DEVICE_SUBOR_MOUSE : DEVICE_PAD;
	case 0x48: return port ? DEVICE_MOUSE : DEVICE_PAD;
	default: return portDevice[port];
	}
}

// Whether the cart has its own sound chip: the Disk System's, MMC5's, Namco 163's, VRC6's, Sunsoft's
// or VRC7's, or an NSF's, which may name any of them.
static bool cartSound(void) {
	static const int mappers[] = { 5, 19, 20, 24, 26, 69, 85 };
	if (nes.cart.disk || nes.board == &boardNsf) {
		return true;
	}
	for (size_t i = 0; i < sizeof(mappers) / sizeof(*mappers); i++) {
		if (nes.cart.mapper == mappers[i]) {
			return true;
		}
	}
	return false;
}

static bool genieOverFits(void);
static bool genieOverPut(bool on);
static bool playingNsf;
static bool keyboardWanted = true; // the on-screen one, by its option
static bool keyboardAtTop;
static enum KeyPages keyboardPlugged(void);

// Shows only the options that do something for the game loaded, with the controllers plugged in and
// the other options' values. Without a game, all of them.
static bool showOptions(void) {
	bool const vs = !loaded || nes.cart.vs;
	bool const dual = !loaded || nes.dual;
	bool const switches = vs || (nes.cart.mapper == CABINET_MAPPER && nes.cart.submapper != CABINET_ADDRESS_LATCH);
	bool const zapper = !loaded || portType(0) == DEVICE_ZAPPER || portType(1) == DEVICE_ZAPPER;
	bool const motion = zapper && (optionIs(environ_cb, "arq_nes_zapper_aim", "Right stick (absolute)") ||
		optionIs(environ_cb, "arq_nes_zapper_aim", "Right stick (pan)"));
	bool const motionOn = motion && !optionIs(environ_cb, "arq_nes_motion_sensor", "Off");
	bool const layers = optionIs(environ_cb, "arq_nes_layer_selection", "On");
	bool const channels = optionIs(environ_cb, "arq_nes_channel_selection", "On");
	struct { const char* key; bool show; } const shown[] = {
		{ "arq_nes_fds_fast", !loaded || nes.cart.disk },
		{ "arq_nes_fds_sides", !loaded || nes.cart.diskSides > 1 },
		{ "arq_nes_game_genie", !loaded || genieOver || genieOverFits() },
		{ "arq_nes_par_game", !loaded || parLoaded },
		{ "arq_nes_cart_code_1", !loaded || ((parLoaded || genieOver) && *parTop) },
		{ "arq_nes_cart_code_2", !loaded || ((parLoaded || genieOver) && *parTop) },
		{ "arq_nes_cart_code_3", !loaded || ((parLoaded || genieOver) && *parTop) },
		{ "arq_nes_cart_code_4", !loaded || (parLoaded && *parTop && !parIsGenie) },
		{ "arq_nes_cart_code_5", !loaded || (parLoaded && *parTop && !parIsGenie) },
		{ "arq_nes_jumper", !loaded || nes.hasJumper || nes.cart.jumper >= 0 },
		{ "arq_nes_lcd_shrink", !loaded || nes.board->screen },
		{ "arq_nes_palette", !optionIs(environ_cb, "arq_nes_filter", "Composite") && !optionIs(environ_cb, "arq_nes_filter", "S-Video") },
		{ "arq_nes_scanlines", optionIs(environ_cb, "arq_nes_filter", "Composite") || optionIs(environ_cb, "arq_nes_filter", "S-Video") },
		{ "arq_nes_volume_cart", !loaded || cartSound() },
		{ "arq_nes_pan_cart", !loaded || cartSound() },
		{ "arq_nes_osk", !loaded || keyboardPlugged() != KEYPAGES_NONE },
		{ "arq_nes_osk_thumbs", !loaded || (keyboardWanted && keyboardPlugged() != KEYPAGES_NONE) },
		{ "arq_nes_osk_type", !loaded || (keyboardWanted && keyboardPlugged() != KEYPAGES_NONE) },
		{ "arq_nes_osk_opacity", !loaded || (keyboardWanted && keyboardPlugged() != KEYPAGES_NONE) },
		{ "arq_nes_osk_place", !loaded || (keyboardWanted && keyboardPlugged() != KEYPAGES_NONE && keyboardPlugged() != KEYPAGES_MAHJONG) },
		{ "arq_nes_zapper_aim", zapper },
		{ "arq_nes_zapper_sensitivity", zapper && !optionIs(environ_cb, "arq_nes_zapper_aim", "Light gun") },
		{ "arq_nes_stick_invert", motion },
		{ "arq_nes_motion_sensor", motion },
		{ "arq_nes_motion_invert", motionOn },
		{ "arq_nes_motion_range", motionOn },
		{ "arq_nes_motion_sensitivity", motionOn },
		{ "arq_nes_motion_rotation", motionOn },
		{ "arq_nes_vs_ppu", vs },
		{ "arq_nes_vs_swap", vs },
		{ "arq_nes_vs_screens", dual },
		{ "arq_nes_layer_background", layers },
		{ "arq_nes_layer_sprites_front", layers },
		{ "arq_nes_layer_sprites_behind", layers },
		{ "arq_nes_channel_pulse1", channels },
		{ "arq_nes_channel_pulse2", channels },
		{ "arq_nes_channel_triangle", channels },
		{ "arq_nes_channel_noise", channels },
		{ "arq_nes_channel_dmc", channels },
		{ "arq_nes_channel_cart", channels && (!loaded || cartSound()) },
	};
	for (size_t i = 0; i < sizeof(shown) / sizeof(*shown); i++) {
		struct retro_core_option_display display = { shown[i].key, shown[i].show };
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
	}
	// A sound chip's voices, for the cart or NSF that has it
	int const nsf = loaded ? nsfChips(&nes) : 0, mapper = nes.cart.mapper;
	bool const chips[] = {
		!loaded || mapper == 24 || mapper == 26 || (nsf & 1),
		!loaded || mapper == 85 || (nsf & 2),
		!loaded || mapper == 69 || (nsf & 32),
		!loaded || (mapper == 19 && nes.cart.submapper != 1 && nes.cart.submapper != 2) || (nsf & 16),
		!loaded || mapper == 5 || (nsf & 8),
	};
	for (int v = 0; v < VOICE_FDS; v++) {
		int const chip = v < VOICE_VRC7_1 ? 0 : v < VOICE_5B_A ? 1 : v < VOICE_N163_1 ? 2 : v < VOICE_MMC5_PULSE1 ? 3 : 4;
		for (int side = 0; side < 2; side++) {
			char key[48];
			snprintf(key, sizeof(key), side ? "arq_nes_pan_%s" : "arq_nes_volume_%s", voiceKeys[v]);
			struct retro_core_option_display display = { key, chips[chip] };
			environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
		}
		char key[48];
		snprintf(key, sizeof(key), "arq_nes_channel_%s", voiceKeys[v]);
		struct retro_core_option_display display = { key, channels && chips[chip] };
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
	}
	for (int i = 1; i <= 16; i++) {
		char key[32];
		snprintf(key, sizeof(key), "arq_nes_vs_dip%d", i);
		struct retro_core_option_display display = { key, i <= 8 ? switches : dual };
		environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
	}
	return true;
}

void retro_set_controller_port_device(unsigned port, unsigned device) {
	if (port < 2) {
		switch (device) {
		case DEVICE_ID_ZAPPER: portDevice[port] = DEVICE_ZAPPER; break;
		case DEVICE_ID_PADDLE: portDevice[port] = DEVICE_PADDLE; break;
		case DEVICE_ID_POWER_PAD: portDevice[port] = DEVICE_POWER_PAD; break;
		case DEVICE_ID_MOUSE: portDevice[port] = DEVICE_MOUSE; break;
		case DEVICE_ID_SUBOR_MOUSE: portDevice[port] = DEVICE_SUBOR_MOUSE; break;
		case DEVICE_ID_RACERMATE: portDevice[port] = DEVICE_RACERMATE; break;
		case DEVICE_ID_U_FORCE: portDevice[port] = port ? DEVICE_PAD : DEVICE_U_FORCE; break;
		case DEVICE_ID_PIANO: portDevice[port] = port ? DEVICE_PAD : DEVICE_PIANO; break;
		case RETRO_DEVICE_NONE: portDevice[port] = DEVICE_NONE; break;
		default: portDevice[port] = DEVICE_PAD; break;
		}
		portChosen[port] = device != RETRO_DEVICE_JOYPAD;
		showOptions();
	}
}

void retro_reset(void) {
	if (loaded) {
		if (nes.dual) {
			nesResetDual(&nes, false);
		} else {
			nesReset(&nes, false);
		}
	}
}

// A save the board keeps partly in its own RAM (batteryRam): one block for the frontend, the
// cartridge's battery RAM then the board's. What the frontend loads goes in before the first frame;
// after that the machine's copy comes back out before each.
static uint8_t* saveBlock;
static bool saveBlockIn;

static uint8_t* boardBatteryRam(size_t* size) {
	return loaded && nes.cart.battery && nes.board->batteryRam ? nes.board->batteryRam(&nes, size) : NULL;
}

static void saveBlockSync(void) {
	size_t size;
	uint8_t* ram = saveBlock ? boardBatteryRam(&size) : NULL;
	if (!ram) {
		return;
	}
	uint32_t const cart = nes.cart.batterySize;
	if (saveBlockIn) {
		memcpy(saveBlock, nes.cart.wram, cart);
		memcpy(saveBlock + cart, ram, size);
	} else {
		memcpy(nes.cart.wram, saveBlock, cart);
		memcpy(ram, saveBlock + cart, size);
		saveBlockIn = true;
	}
}

static int turboPeriod = 4;
static bool allowOpposing;
static bool leftStickDpad;
static int fourPlayers, expansion, zapperAim, zapperSpeed = 100;
static int motionSensor, motionSpeed = 100, motionRotation, stickInvert, motionInvert;
static bool motionWhole;
static int vsSwap;
static unsigned coinFrames[4];
static bool fdsFast;

// Names each button for the frontend's controls menu, the left stick as the D-pad while Left Stick as
// D-Pad is on.
static void giveDescriptors(void) {
	static const struct { unsigned id; const char* name; } buttons[] = {
		{ RETRO_DEVICE_ID_JOYPAD_LEFT, "Left" }, { RETRO_DEVICE_ID_JOYPAD_UP, "Up" },
		{ RETRO_DEVICE_ID_JOYPAD_DOWN, "Down" }, { RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right" },
		{ RETRO_DEVICE_ID_JOYPAD_B, "B" }, { RETRO_DEVICE_ID_JOYPAD_A, "A" },
		{ RETRO_DEVICE_ID_JOYPAD_SELECT, "Select (VS. System: Coin)" }, { RETRO_DEVICE_ID_JOYPAD_START, "Start" },
		{ RETRO_DEVICE_ID_JOYPAD_X, "Turbo A" }, { RETRO_DEVICE_ID_JOYPAD_Y, "Turbo B" },
	};
	static struct retro_input_descriptor descriptors[4 * 12 + 10];
	unsigned count = 0;
	for (unsigned port = 0; port < 4; port++) {
		for (unsigned i = 0; i < 10; i++) {
			descriptors[count++] = (struct retro_input_descriptor) { port, RETRO_DEVICE_JOYPAD, 0, buttons[i].id, buttons[i].name };
		}
		if (leftStickDpad) {
			descriptors[count++] = (struct retro_input_descriptor) { port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "D-Pad Left / D-Pad Right" };
			descriptors[count++] = (struct retro_input_descriptor) { port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "D-Pad Up / D-Pad Down" };
		}
	}
	descriptors[count++] = (struct retro_input_descriptor) { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Microphone" };
	descriptors[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Disk System: Swap Disk; VS. System: Service; Cabinets: Coin or Game Select; Datach, Barcode Battler: Swipe Barcode; Keyboards, Mahjong: On-Screen Keyboard" };
	descriptors[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Zapper Aim X" };
	descriptors[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "Zapper Aim Y" };
	descriptors[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "Zapper Trigger" };
	descriptors[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "Zapper Trigger Off Screen" };
	descriptors[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Zapper: Center Crosshair; Disk System with a keyboard: On-Screen Keyboard" };
	descriptors[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Fast-Forward" };
	descriptors[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Zapper Fine Aim" };
	descriptors[count] = (struct retro_input_descriptor) { 0, 0, 0, 0, NULL };
	environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void*) descriptors);
}

static void readInputOptions(void) {
	const char* period = optionValue(environ_cb, "arq_nes_turbo_period");
	turboPeriod = period && !strcmp(period, "off") ? 0 : period ? atoi(period) : 4;
	if (turboPeriod && (turboPeriod < TURBO_FEWEST || turboPeriod > TURBO_MOST)) {
		turboPeriod = 4;
	}
	allowOpposing = optionChoice(environ_cb, "arq_nes_opposing", onOffChoices, 2, 0);
	bool stickDpad = optionChoice(environ_cb, "arq_nes_left_stick_dpad", onOffChoices, 2, 1);
	if (stickDpad != leftStickDpad) {
		leftStickDpad = stickDpad;
		giveDescriptors();
	}
	fourPlayers = optionChoice(environ_cb, "arq_nes_four_players", fourPlayerChoices, 4, AUTO);
	keyboardWanted = optionChoice(environ_cb, "arq_nes_osk", onOffChoices, 2, 1);
	oskPadThumbs(optionIs(environ_cb, "arq_nes_osk_thumbs", "Buttons"));
	oskTypeWith(optionIs(environ_cb, "arq_nes_osk_type", "l_r") ? OSK_TYPE_L_R
		: optionIs(environ_cb, "arq_nes_osk_type", "l2_r2") ? OSK_TYPE_L2_R2 : OSK_TYPE_AUTO);
	const char* const hides = optionValue(environ_cb, "arq_nes_osk_opacity");
	oskOpacity(hides ? (unsigned) atoi(hides) : 50);
	keyboardAtTop = optionIs(environ_cb, "arq_nes_osk_place", "top");
	zapperAim = optionChoice(environ_cb, "arq_nes_zapper_aim", aimChoices, 4, AIM_STICK_PAN);
	motionRotation = optionChoice(environ_cb, "arq_nes_motion_rotation", rotationChoices, 4, 0);
	stickInvert = optionChoice(environ_cb, "arq_nes_stick_invert", invertChoices, 4, 0);
	motionInvert = optionChoice(environ_cb, "arq_nes_motion_invert", invertChoices, 4, 0);
	zapperSpeed = optionChoice(environ_cb, "arq_nes_zapper_sensitivity", sensitivityChoices, 7, 100);
	motionSensor = optionChoice(environ_cb, "arq_nes_motion_sensor", sensorChoices, 3, SENSOR_OFF);
	motionSpeed = optionChoice(environ_cb, "arq_nes_motion_sensitivity", sensitivityChoices, 7, 100);
	motionWhole = optionIs(environ_cb, "arq_nes_motion_range", "Whole screen");
	fdsFast = optionChoice(environ_cb, "arq_nes_fds_fast", onOffChoices, 2, 0);
	nes.diskByHand = optionIs(environ_cb, "arq_nes_fds_sides", "Manual");
	vsSwap = optionChoice(environ_cb, "arq_nes_vs_swap", autoOnOffChoices, 3, AUTO);
	for (int board = 0; board < 2; board++) {
		struct InputConfig* in = board ? &sub.input : &nes.input;
		in->vsDip = 0;
		for (int i = 0; i < 8; i++) {
			char key[24];
			snprintf(key, sizeof(key), "arq_nes_vs_dip%d", board * 8 + i + 1);
			in->vsDip |= optionChoice(environ_cb, key, onOffChoices, 2, 0) << i;
		}
	}
	expansion = optionChoice(environ_cb, "arq_nes_expansion", expansionChoices,
		sizeof(expansionChoices) / sizeof(expansionChoices[0]), AUTO);
}

static bool extraButtons;

static uint8_t readPad(unsigned port) {
	// NES bits: A, B, Select, Start, Up, Down, Left, Right
	static const unsigned ids[8] = {
		RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_START,
		RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
	};
	uint8_t pad = 0;
	for (int i = 0; i < 8; i++) {
		if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, ids[i])) {
			pad |= 1 << i;
		}
	}
	// Turbo A and B: held for the first half of each period, up to 15 frames (X and Y are a set's own
	// buttons on the sets with more, and Y is one of the RacerMate bike's). Counted by the console's own
	// frames, which states hold: netplay's players and run-ahead press on the same ones.
	bool const bike = port < 2 && nes.input.device[port] == DEVICE_RACERMATE;
	if (turboPeriod && !extraButtons && !bike && (int) (nes.ppu.frame % (unsigned) turboPeriod) < (turboPeriod / 2 < 15 ? turboPeriod / 2 : 15)) {
		if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X)) {
			pad |= 0x01;
		}
		if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y)) {
			pad |= 0x02;
		}
	}
	// (libretro numbers the four directions as the pad's bits are)
	if (leftStickDpad) {
		pad |= (uint8_t) stickDpadHeld(input_state_cb, port);
	}
	// A pad can't press opposite directions at once
	if (!allowOpposing) {
		if ((pad & 0x30) == 0x30) {
			pad &= ~0x30;
		}
		if ((pad & 0xC0) == 0xC0) {
			pad &= ~0xC0;
		}
	}
	return pad;
}

// The Power Pads' 12 buttons, 1 to 12, from a controller's
static const unsigned matButtons[12] = {
	RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A,
	RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_DOWN,
	RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R, RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_START,
};

static uint16_t readMat(unsigned port) {
	uint16_t buttons = 0;
	for (int i = 0; i < 12; i++) {
		if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, matButtons[i])) {
			buttons |= 1 << i;
		}
	}
	return buttons;
}

static int touchX, touchY, touchFrames;

// The crosshair the mouse and stick move, in 256ths of a pixel, and whether it's drawn
static int crossX = 128 << 8, crossY = 120 << 8;
static bool crossShown;
enum { MAHJONG_TILES = 14 };
static int stickX = -1, stickY;

// Fine aim: the crosshair's speed in 256ths, from all of it down to a quarter as L2 is pulled
static int fineAim(void) {
	int pull = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L2);
	if (!pull && input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2)) {
		pull = 0x7FFF;
	}
	return 256 - pull * 192 / 0x7FFF;
}

static struct retro_sensor_interface sensors;
static int sensorOn = -1;
static bool motionCentered;
static float motionX, motionY, tiltMiddleRight, tiltMiddleDown;
static int motionLastX, motionLastY;

// Turns the frontend's accelerometer or gyroscope on while a Zapper aims by the device's motion
static void useSensor(int sensor) {
	if (sensor >= 0 && !sensors.set_sensor_state && !environ_cb(RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE, &sensors)) {
		memset(&sensors, 0, sizeof(sensors));
	}
	if (!sensors.set_sensor_state || sensor == sensorOn) {
		return;
	}
	if (sensorOn >= 0) {
		sensors.set_sensor_state(0, sensorOn == SENSOR_GYROSCOPE ? RETRO_SENSOR_GYROSCOPE_DISABLE : RETRO_SENSOR_ACCELEROMETER_DISABLE, 60);
	}
	sensorOn = sensor >= 0 && sensors.set_sensor_state(0, sensor == SENSOR_GYROSCOPE ? RETRO_SENSOR_GYROSCOPE_ENABLE : RETRO_SENSOR_ACCELEROMETER_ENABLE, 60) ? sensor : -1;
	motionCentered = false;
}

// The device's motion, in right stick units to add to the stick: how far it's tilted from where it
// was held (smoothed over a few frames, as the accelerometer feels the hands too), or how far it's
// turned, since R3 was last pressed or aiming started. About 20° moves the crosshair a quarter of the
// screen at 100%, or with Whole Screen, from the middle to the edge. Nothing with no readings.
static void deviceMotion(int* x, int* y) {
	*x = *y = 0;
	if (sensorOn < 0) {
		return;
	}
	bool const gyro = sensorOn == SENSOR_GYROSCOPE;
	unsigned const first = gyro ? RETRO_SENSOR_GYROSCOPE_X : RETRO_SENSOR_ACCELEROMETER_X;
	float const sensorX = sensors.get_sensor_input(0, first);
	float const sensorY = sensors.get_sensor_input(0, first + 1);
	float const sensorZ = sensors.get_sensor_input(0, first + 2);
	if (!gyro && sensorX == 0 && sensorY == 0 && sensorZ == 0) {
		return;
	}
	// The sensor's axes turned to the screen's, for a frontend that passes them on as the device has them
	static const float turns[4][4] = { { 1, 0, 0, 1 }, { 0, -1, 1, 0 }, { -1, 0, 0, -1 }, { 0, 1, -1, 0 } };
	const float* const turn = turns[motionRotation];
	float const alongX = turn[0] * sensorX + turn[1] * sensorY, alongY = turn[2] * sensorX + turn[3] * sensorY;
	float const range = motionWhole ? 0x7FFF : 0x7FFF / 2;
	bool const center = !motionCentered || input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3);
	motionCentered = true;
	if (gyro) {
		// Turning the device right moves the crosshair right, tipping its top back moves it up
		float const scale = range / (20 * 3.14159265f / 180) * motionSpeed / 100 / 60;
		if (center) {
			motionX = motionY = 0;
		}
		motionX = fmaxf(-range, fminf(range, motionX + (fabsf(alongY) > 0.003f ? alongY : 0) * scale));
		motionY = fmaxf(-range, fminf(range, motionY - (fabsf(alongX) > 0.003f ? alongX : 0) * scale));
	} else {
		// The sensor reads the push that holds the device up, so a side tipped down reads away from it
		float const right = -alongX, down = alongY;
		if (center) {
			tiltMiddleRight = right;
			tiltMiddleDown = down;
		}
		float const scale = range * 3 / 9.80665f * motionSpeed / 100;
		motionX += (fmaxf(-range, fminf(range, (right - tiltMiddleRight) * scale)) - motionX) / 3;
		motionY += (fmaxf(-range, fminf(range, (down - tiltMiddleDown) * scale)) - motionY) / 3;
	}
	*x = (int) motionX;
	*y = (int) motionY;
}

// A pan's move this frame in 256ths of a pixel: the push past the dead zone, squared, so small pushes
// aim finely and a full one crosses the screen in about a third of a second at 100%
static int panStep(int push, int speed) {
	int const dead = 0x1000, size = abs(push);
	if (size <= dead) {
		return 0;
	}
	float const amount = (float) (size - dead) / (0x7FFF - dead);
	int const step = (int) (amount * amount * 12 * 256 * speed / 25600);
	return push < 0 ? -step : step;
}

// The screens side by side in the picture, which the aim goes across: a DualSystem's two, or one
static int aimScreens(void) {
	return nes.dual && screens == SCREENS_BOTH && nes.cart.vsHardware != 6 ? 2 : 1;
}

// Aim from the mouse, the stick or the device's motion: false for the light gun
static bool aimCrosshair(unsigned port, bool* trigger, bool* away) {
	int const width = NES_WIDTH - 2 * cropHorizontal;
	int left = cropHorizontal << 8, right = (cropHorizontal + aimScreens() * width - 1) << 8;
	int top = cropVertical << 8, bottom = (NES_HEIGHT - 1 - cropVertical) << 8;
	int fine = fineAim(), speed = zapperSpeed * fine;
	switch (zapperAim) {
	case AIM_MOUSE:
		// Half a pixel a count at 100%, from this port's mouse and the first one
		for (unsigned p = 0; p <= port; p += port ? port : 1) {
			crossX += input_state_cb(p, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X) * 128 * speed / 25600;
			crossY += input_state_cb(p, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y) * 128 * speed / 25600;
			*trigger |= input_state_cb(p, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT) != 0;
			*away |= input_state_cb(p, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT) != 0;
		}
		break;
	case AIM_STICK:
	case AIM_STICK_PAN: {
		int x = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
		int y = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
		int mx, my;
		deviceMotion(&mx, &my);
		x = stickInvert & 1 ? -x : x;
		y = stickInvert & 2 ? -y : y;
		mx = motionInvert & 1 ? -mx : mx;
		my = motionInvert & 2 ? -my : my;
		if (zapperAim == AIM_STICK) {
			x = x + mx < -0x7FFF ? -0x7FFF : x + mx > 0x7FFF ? 0x7FFF : x + mx;
			y = y + my < -0x7FFF ? -0x7FFF : y + my > 0x7FFF ? 0x7FFF : y + my;
			// With fine aim, the stick's moves count for less from where the crosshair is
			int sx = left + (x + 0x8000) * ((right - left) >> 8) / 0xFFFF * 256;
			int sy = top + (y + 0x8000) * ((bottom - top) >> 8) / 0xFFFF * 256;
			if (fine < 256 && stickX >= 0) {
				crossX += (sx - stickX) * fine / 256;
				crossY += (sy - stickY) * fine / 256;
			} else {
				crossX = sx;
				crossY = sy;
			}
			stickX = sx;
			stickY = sy;
		} else {
			// Up to 12 pixels a frame at 100%, past a small dead zone, slower the less the stick is pushed,
			// and the motion's change since the last frame
			crossX += panStep(x, speed);
			crossY += panStep(y, speed);
			crossX += (int) ((int64_t) (mx - motionLastX) * (right - left) / 0xFFFF * fine / 256);
			crossY += (int) ((int64_t) (my - motionLastY) * (bottom - top) / 0xFFFF * fine / 256);
		}
		motionLastX = mx;
		motionLastY = my;
		*trigger |= input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R) != 0;
		*away |= input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L) != 0;
		break;
	}
	default:
		return false;
	}
	if (input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3)) {
		crossX = left + (width - 1) * 128;
		crossY = (top + bottom) / 2;
	}
	crossX = crossX < left ? left : crossX > right ? right : crossX;
	crossY = crossY < top ? top : crossY > bottom ? bottom : crossY;
	return true;
}

// The crosshair, each of its pixels the inverse of the picture's under it (as melonDS draws its cursor),
// on a picture of that size, from left and top of the console's
static void drawCrosshair(int width, int height, int left, int top, int scale) {
	int cx = (crossX >> 8) - left, cy = (crossY >> 8) - top;
	for (int d = -4; d <= 4; d++) {
		int points[2][2] = { { cx + d, cy }, { cx, cy + d } };
		for (int i = d ? 0 : 1; i < 2; i++) {
			int x = points[i][0], y = points[i][1];
			if (x >= 0 && x < width && y >= 0 && y < height) {
				for (int s = 0; s < scale; s++) {
					video[(y * width + x) * scale + s] ^= 0xFFFF;
				}
			}
		}
	}
}

// A drawing pad's pen or the tablet's stylus: a touch, the mouse with its button, or controller 1's D-pad with Y. Netplay
// carries only the controller. The pen's place is kept in the state, from the screen's middle, for
// the frames netplay and run-ahead go back over; vtHigh is whether the D-pad moved it last.
static void readPen(void) {
	struct InputConfig* in = &nes.input;
	struct InputState* st = &nes.inputState;
	static int mouseX, mouseY;
	int penX = NES_WIDTH / 2 + (int16_t) st->knob[0], penY = NES_HEIGHT / 2 + (int16_t) st->knob[1];
	bool touch = input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED);
	bool click = input_state_cb(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER);
	int x = touch ? input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X)
		: input_state_cb(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X);
	int y = touch ? input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y)
		: input_state_cb(0, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
	int left = cropHorizontal, top = cropVertical, width = NES_WIDTH - 2 * left, height = NES_HEIGHT - 2 * top;
	// No mouse (or netplay) reads 0, 0
	if (touch || click || ((x || y) && (x != mouseX || y != mouseY))) {
		penX = left + (x + 0x7FFF) * width / 0xFFFF;
		penY = top + (y + 0x7FFF) * height / 0xFFFF;
		st->vtHigh = 0;
	}
	if (!touch) {
		mouseX = x;
		mouseY = y;
	}
	// The game has the D-pad's Up and Down lines on the drawing pad's
	uint8_t const pad = nes.pads[0] & 0xF0;
	nes.pads[0] &= 0x0F;
	st->vtCount = pad ? (uint8_t) (st->vtCount + (st->vtCount < 0xFF)) : 0;
	if (pad) {
		int const step = 1 + (st->vtCount > 8) + (st->vtCount > 24);
		penX += pad & 0x80 ? step : pad & 0x40 ? -step : 0;
		penY += pad & 0x20 ? step : pad & 0x10 ? -step : 0;
		st->vtHigh = 1;
	}
	penX = penX < left ? left : penX >= left + width ? left + width - 1 : penX;
	penY = penY < top ? top : penY >= top + height ? top + height - 1 : penY;
	st->knob[0] = (uint16_t) (penX - NES_WIDTH / 2);
	st->knob[1] = (uint16_t) (penY - NES_HEIGHT / 2);
	in->zapperX = (int16_t) penX;
	in->zapperY = (int16_t) penY;
	in->zapperTrigger = touch || click || (nes.extraButtons & 2);
	crossShown = st->vtHigh;
	crossX = penX << 8;
	crossY = penY << 8;
}

static uint16_t held(unsigned port, const unsigned* ids, int count) {
	uint16_t buttons = 0;
	for (int i = 0; i < count; i++) {
		buttons |= (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, ids[i]) != 0) << i;
	}
	return buttons;
}

// The punching bag: left hook, right move, left move, right hook, left jab, body, right jab, straight
static const unsigned bagButtons[8] = {
	RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_R,
	RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_UP,
};

// The Party Tap's buttons 1 to 3, and 4 to 6 on controller 2
static const unsigned tapButtons[3] = { RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_R };

// A mouse: the port's or the first one, or a stick or the D-pad with A and B for its buttons. knob
// gathers its movement in half counts until the game reads it.
static void readMouse(unsigned port) {
	struct InputState* st = &nes.inputState;
	int move[2] = { 0, 0 };
	uint16_t buttons = 0;
	for (unsigned p = 0; p <= port; p++) {
		move[0] += input_state_cb(p, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
		move[1] += input_state_cb(p, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
		buttons |= (input_state_cb(p, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT) != 0)
			| (input_state_cb(p, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT) != 0) << 1;
	}
	uint8_t const pad = readPad(port);
	int const x = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
	int const y = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
	move[0] += x / 0x1000 + (pad & 0x80 ? 4 : pad & 0x40 ? -4 : 0);
	move[1] += y / 0x1000 + (pad & 0x20 ? 4 : pad & 0x10 ? -4 : 0);
	for (int i = 0; i < 2; i++) {
		int const moved = (int16_t) st->knob[i] + move[i];
		st->knob[i] = (uint16_t) (moved < -127 ? -127 : moved > 127 ? 127 : moved);
	}
	nes.input.powerPad = buttons | (pad & 3);
}

// The U-Force's sensors, as near as they read while their button's held: the left column from the top on
// L, Up, Left and Down, the right on R, A and B, the topmost on X or L2 and the bottom one, which is the
// same as A's to the game, on R2
static void readUForce(void) {
	static const unsigned ids[8] = { RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A,
		RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R,
		RETRO_DEVICE_ID_JOYPAD_X };
	struct UForce* u = INPUT_STORE(&nes, UForce);
	uint16_t const buttons = held(0, ids, 8);
	for (int i = 0; i < 8; i++) {
		int near = buttons >> i & 1 ? 30 : 0;
		if (i == 2 || i == 7) {
			int const pull = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON,
				i == 2 ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2) * 30 / 0x7FFF;
			near = pull > near ? pull : near;
		}
		u->sensors[i] = (uint8_t) near;
	}
	u->buttons = (readPad(0) & 0x04) >> 1 | (readPad(0) & 0x08) >> 3;
}

// The trainer's bike: R2 or A pedals, up to 30 mph, and it coasts when let go. The power is what that
// speed takes on a flat road, about, and the pulse follows it. Its panel's buttons are Start (F1),
// Select (F2, the display), Y (F3, set), B (reset), Up and Down.
static void readRacermate(unsigned port) {
	struct Racermate* r = INPUT_STORE(&nes, Racermate) + port;
	uint8_t const pad = readPad(port);
	int pull = input_state_cb(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_R2);
	if ((pad & 1) || (!pull && input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2))) {
		pull = 0x7FFF;
	}
	int const wanted = pull * 1500 / 0x7FFF, speed = r->speed > 1500 ? 1500 : r->speed;
	r->speed = (uint16_t) (speed + (wanted > speed + 4 ? 5 : wanted < speed - 2 ? -3 : wanted - speed));
	int const mph = r->speed / 50;
	int const watts = pull ? mph * 5 / 2 + mph * mph * mph / 87 : 0;
	r->power = (uint16_t) (watts * 4 / 3);
	r->pulse = (uint8_t) (70 + mph * 3);
	bool const set = input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y);
	r->buttons = (uint8_t) ((pad & 2) >> 1 | (pad & 8) >> 2 | set << 2 | (pad & 0x10) >> 1 | (pad & 4) << 2 | (pad & 0x20));
}

// The piano: a MIDI keyboard plugged into the frontend, or two rows of octaves on the computer's (Z is
// the C below middle C, Q middle C), with space its pedal and F1 to F8 its panel. What the game has it
// play goes to the frontend's MIDI output. The game's controller is in port 2.
static uint8_t midiVelocity[PIANO_KEYS];
static bool midiPedal;

static void readPiano(void) {
	static const uint16_t computer[29] = { RETROK_z, RETROK_s, RETROK_x, RETROK_d, RETROK_c, RETROK_v, RETROK_g, RETROK_b,
		RETROK_h, RETROK_n, RETROK_j, RETROK_m, RETROK_q, RETROK_2, RETROK_w, RETROK_3, RETROK_e, RETROK_r, RETROK_5,
		RETROK_t, RETROK_6, RETROK_y, RETROK_7, RETROK_u, RETROK_i, RETROK_9, RETROK_o, RETROK_0, RETROK_p };
	struct retro_midi_interface midi;
	memset(&midi, 0, sizeof(midi));
	if (environ_cb(RETRO_ENVIRONMENT_GET_MIDI_INTERFACE, &midi) && midi.input_enabled && midi.input_enabled()) {
		static uint8_t message[3];
		static int length;
		uint8_t byte;
		while (midi.read(&byte)) {
			if (byte >= 0xF8) {
				continue;
			}
			if (byte & 0x80) {
				message[0] = byte;
				length = 1;
				continue;
			}
			if (!length) {
				continue;
			}
			message[length++] = byte;
			if (length < 3) {
				continue;
			}
			// The next one may leave out its status byte
			length = 1;
			int const key = message[1] - PIANO_LOWEST, kind = message[0] >> 4;
			if ((kind == 8 || kind == 9) && key >= 0 && key < PIANO_KEYS) {
				midiVelocity[key] = kind == 9 ? message[2] : 0;
			} else if (kind == 11 && message[1] == 0x40) {
				midiPedal = message[2] >= 0x40;
			}
		}
	}
	uint8_t velocity[PIANO_KEYS], panel = 0;
	memcpy(velocity, midiVelocity, sizeof(velocity));
	for (int i = 0; i < 29; i++) {
		if (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, computer[i])) {
			velocity[48 - PIANO_LOWEST + i] = 0x50;
		}
	}
	for (int i = 0; i < 8; i++) {
		panel |= (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_F1 + i) != 0) << i;
	}
	pianoPlay(&nes, velocity, midiPedal || input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_SPACE), panel);
	nes.pads[1] |= readPad(0);
	const uint8_t* unused;
	pianoSent(&unused);
}

// What the game sent the piano this frame, unless it's one the player won't hear (run-ahead)
static void playPiano(void) {
	const uint8_t* bytes;
	int const count = pianoSent(&bytes);
	int av = RETRO_AV_ENABLE_AUDIO;
	struct retro_midi_interface midi;
	memset(&midi, 0, sizeof(midi));
	if (!count || (environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av) && !(av & RETRO_AV_ENABLE_AUDIO))
		|| !environ_cb(RETRO_ENVIRONMENT_GET_MIDI_INTERFACE, &midi) || !midi.output_enabled || !midi.output_enabled()) {
		return;
	}
	for (int i = 0; i < count; i++) {
		midi.write(bytes[i], 0);
	}
	midi.flush();
}

// The pachinko dial: R2 or the right stick turned right, sprung back when let go, or where the mouse
// leaves it. At rest it reads 3, fully turned about 115 (NESdev Wiki).
static void readDial(void) {
	int turn = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_R2);
	int const stick = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
	if (!turn && input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2)) {
		turn = 0x7FFF;
	}
	turn = stick > turn ? stick : turn;
	int const mouse = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
	int dial = nes.inputState.paddle;
	if (turn > 0x800) {
		dial = 3 + turn * 112 / 0x7FFF;
		nes.inputState.vtHigh = 1;
	} else if (nes.inputState.vtHigh) {
		dial = 3;
		nes.inputState.vtHigh = 0;
	}
	dial += mouse;
	nes.inputState.paddle = (uint8_t) (dial < 3 ? 3 : dial > 115 ? 115 : dial);
}

// The motorcycle: Left and Right steer, and lean it too with the stick pushed all the way; A is the fast
// throttle, R with it the turbo, R2 any of the three; B brakes, L changes gear, Down lifts the wheel
static void readBike(void) {
	struct InputState* st = &nes.inputState;
	uint8_t const pad = nes.pads[0];
	int const x = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
	int pull = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_R2);
	bool const turbo = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R);
	bool const gear = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L);
	// The gear is a switch (vtHigh), and vtCount whether L was down
	st->vtHigh ^= gear && !st->vtCount;
	st->vtCount = gear;
	if (pad & 1) {
		pull = turbo ? 0x7FFF : 0x5000;
	}
	int const throttle = pull > 0x6000 ? 0x01 : pull > 0x3000 ? 0x10 : pull > 0x800 ? 0x20 : 0;
	int const handlebar = 0x01 | (x > 0x7000 ? 0x02 : 0) | (x < -0x7000 ? 0x04 : 0) | (pad & 0x80 || x > 0x2000 ? 0x08 : 0)
		| (pad & 0x40 || x < -0x2000 ? 0x10 : 0) | (pad & 2 ? 0x20 : 0) | (st->vtHigh ? 0x40 : 0) | (pad & 0x20 ? 0x80 : 0);
	nes.input.powerPad = (uint16_t) (throttle | (pad & 8 ? 0x40 : 0) | (pad & 4 ? 0x80 : 0) | handlebar << 8);
}

// The mahjong panel from controller 1, for netplay and devices with no keyboard: Left and Right pick a
// tile's letter (vtHigh, kept in the state), A presses it, and the other buttons are the calls
static void mahjongPad(void) {
	struct InputState* st = &nes.inputState;
	uint8_t const pad = nes.pads[0], turn = pad & 0xC0;
	// Held, it goes on after 20 frames, a letter each 6
	st->knob[0] = turn ? (uint16_t) (st->knob[0] + 1) : 0;
	int const move = st->knob[0] == 1 || (st->knob[0] > 20 && st->knob[0] % 6 == 0) ? (turn & 0x80 ? 1 : MAHJONG_TILES - 1) : 0;
	st->vtHigh = (uint8_t) ((st->vtHigh + move) % MAHJONG_TILES);
	// The mark shows for 10 seconds after the pad's last use (knob[1]); while it's hidden, A only shows
	// it (powerLow[0], until A is let go)
	st->powerLow[0] = (pad & 1) && (st->powerLow[0] || !st->knob[1]);
	st->knob[1] = turn || (pad & 1) ? 600 : (uint16_t) (st->knob[1] - (st->knob[1] > 0));
	bool ron = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R);
	const uint16_t keys[] = { (pad & 1) && !st->powerLow[0] ? RETROK_a + st->vtHigh : 0,
		pad & 2 ? RETROK_LALT : 0, nes.extraButtons & 1 ? RETROK_LCTRL : 0,
		nes.extraButtons & 2 ? RETROK_SPACE : 0, nes.extraButtons & 4 ? RETROK_LSHIFT : 0, ron ? RETROK_z : 0 };
	for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		if (keys[i]) {
			nes.keys[keys[i] >> 3] |= 1 << (keys[i] & 7);
		}
	}
}

// The mark on the tile A plays: its letter's cell in inverse, and a line under it
static void drawTileMark(int scale) {
	int const left = 8 + nes.inputState.vtHigh * 16;
	for (int y = 192; y < 229; y++) {
		if (y < 201 || y > 225) {
			for (int x = left * scale; x < (left + 16) * scale; x++) {
				video[y * NES_WIDTH * scale + x] ^= 0xFFFF;
			}
		}
	}
}

// Auto, for a header that names a mouse in the first port: the controller until the frontend's mouse moves
// or clicks, and again once a button's pressed. Such games take either, and some ask for Start. In the
// state (vtCount, whether the mouse was used last), as rewind and netplay run frames again.
static bool mouseLast(void) {
	struct InputState* st = &nes.inputState;
	if (input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X) || input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y)
		|| input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT)
		|| input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT)) {
		st->vtCount = 1;
	} else if (st->vtCount && readPad(0)) {
		st->vtCount = 0;
	}
	return st->vtCount;
}

// What an NES 2.0 header's default expansion device names
static uint8_t namedExpansion(void) {
	return nes.cart.nes2 ? nes.cart.header[15] & 0x7F : 0;
}

// Players 3 and 4: through a Four Score (1), the Famicom's adapter (2) or not at all
static int playersPlugged(void) {
	uint8_t const named = namedExpansion();
	return fourPlayers != AUTO ? fourPlayers : named == 0x02 ? 1 : (named == 0x03 || named == 0x06) ? 2 : 0;
}

// The expansion port's device, by the option or on Auto the header
static int expansionPlugged(void) {
	int port = expansion;
	if (port == AUTO) {
		port = EXPANSION_NONE;
		switch (namedExpansion()) {
		case 0x0D:
		case 0x0E:
		case 0x1A: port = EXPANSION_MAT; break;
		case 0x10:
		case 0x11: port = EXPANSION_PADDLE; break;
		case 0x12: port = EXPANSION_HYPER_SHOT; break;
		case 0x13: port = EXPANSION_PACHINKO; break;
		case 0x14: port = EXPANSION_PUNCHING_BAG; break;
		case 0x15: port = EXPANSION_MAHJONG; break;
		case 0x16: port = EXPANSION_PARTY_TAP; break;
		case 0x17: port = EXPANSION_TABLET; break;
		case 0x18: port = EXPANSION_BARCODE; break;
		case 0x1B: port = EXPANSION_BIKE; break;
		case 0x23: port = EXPANSION_KEYBOARD; break;
		case 0x26:
		case 0x27:
		case 0x28:
		case 0x36: port = EXPANSION_SUBOR_KEYBOARD; break;
		}
	}
	return port;
}

// The keyboard or panel the game has, for the on-screen one
static enum KeyPages keyboardPlugged(void) {
	if (!loaded || playingNsf || nes.dual || portType(0) > DEVICE_SUBOR_MOUSE || portType(1) > DEVICE_SUBOR_MOUSE) {
		return KEYPAGES_NONE; // (those ports' devices take the keyboard's place)
	}
	if (nes.board == &boardYuxing) {
		return KEYPAGES_YUXING;
	}
	if (arcadeSetup.controls > ARCADE_BUILT_IN_PADS) {
		return arcadeSetup.controls == ARCADE_MAHJONG ? KEYPAGES_MAHJONG : KEYPAGES_NONE;
	}
	if (playersPlugged() == 2) {
		return KEYPAGES_NONE;
	}
	switch (expansionPlugged()) {
	case EXPANSION_KEYBOARD:
		return KEYPAGES_FAMICOM;
	case EXPANSION_SUBOR_KEYBOARD:
		return KEYPAGES_SUBOR;
	case EXPANSION_MAHJONG:
		return KEYPAGES_MAHJONG;
	}
	return KEYPAGES_NONE;
}

// --- The on-screen keyboard ---

static void offerKeyboard(void) {
	keyPagesUse(keyboardWanted ? keyboardPlugged() : KEYPAGES_NONE);
}

static void updateKeyboard(void) {
	offerKeyboard();
	// The mahjong panel goes over the top of the picture, as a hand's tiles are along its bottom
	oskAtTop(keyboardAtTop || keyboardPlugged() == KEYPAGES_MAHJONG);
	if (oskHas()) {
		// (L3 changes a disk's side)
		unsigned const opens = nes.cart.diskSides ? RETRO_DEVICE_ID_JOYPAD_R3 : RETRO_DEVICE_ID_JOYPAD_L3;
		oskUpdate(oskButtons(frontendInput, 0, frontendInput(0, RETRO_DEVICE_JOYPAD, 0, opens)));
	}
}

static void pressKey(const struct OskKey* key) {
	if (key->target == KEY_PAD) {
		nes.pads[0] |= (uint8_t) key->code;
	} else {
		nes.keys[key->code >> 3] |= (uint8_t) (1 << (key->code & 7));
	}
}

// The device whose state is in the keyboard's place, by number; whichever is plugged in, once a state is loaded
enum { STORED_BY_STATE = 0xFF };
static uint8_t stored;

static void readDevices(void) {
	struct InputConfig* in = &nes.input;
	crossShown = false;
	in->device[0] = portType(0);
	if (!portChosen[0] && (in->device[0] == DEVICE_MOUSE || in->device[0] == DEVICE_SUBOR_MOUSE) && !mouseLast()) {
		in->device[0] = DEVICE_PAD;
	}
	in->device[1] = portType(1);
	uint8_t const named = namedExpansion();
	int const players = playersPlugged();
	int port = expansionPlugged();
	// The port's device and a Barcode Battler keep their state in the same place
	if (port == EXPANSION_BARCODE && (in->device[0] > DEVICE_SUBOR_MOUSE || in->device[1] > DEVICE_SUBOR_MOUSE)) {
		port = EXPANSION_NONE;
	}
	// Two different ones in the ports: the first stays
	if (in->device[0] > DEVICE_SUBOR_MOUSE && in->device[1] > DEVICE_SUBOR_MOUSE && in->device[0] != in->device[1]) {
		in->device[1] = DEVICE_PAD;
	}
	in->fourScore = players == 1;
	// The Bandai Hyper Shot is a pad on the line a third player's is, and a Zapper
	bool const gunPad = named == 0x0A && players == 0 && port == EXPANSION_NONE;
	in->expansion = players == 2 || gunPad ? EXPANSION_HORI : (uint8_t) port;
	in->padsEndLow = arcadeSetup.controls != ARCADE_PADS;
	if (arcadeSetup.controls > ARCADE_BUILT_IN_PADS) {
		static const uint8_t controls[] = { EXPANSION_NONE, EXPANSION_NONE, EXPANSION_VT_SENSOR, EXPANSION_VT_PINBALL,
			EXPANSION_VT_MAHJONG, EXPANSION_VT_MOTION, EXPANSION_VT_BUTTONS, EXPANSION_VT_SWITCHES, EXPANSION_NONE,
			EXPANSION_VT_KEYPAD, EXPANSION_VT_DRAWING, EXPANSION_NONE };
		in->expansion = controls[arcadeSetup.controls];
	}
	extraButtons = arcadeSetup.controls == ARCADE_PINBALL || arcadeSetup.controls == ARCADE_BUTTONS
		|| arcadeSetup.controls == ARCADE_SWITCHES || arcadeSetup.controls == ARCADE_KEYPAD
		|| arcadeSetup.controls == ARCADE_MAHJONG || arcadeSetup.controls == ARCADE_DRAWING || in->expansion == EXPANSION_TABLET;
	nes.extraButtons = 0;
	if (extraButtons) {
		static const unsigned ids[3] = { RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_L };
		for (int i = 0; i < 3; i++) {
			nes.extraButtons |= (input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, ids[i]) != 0) << i;
		}
	}
	// A d-pad wired a quarter turn round, set right for a picture shown turned back
	bool const turned = arcadeSetup.controls == ARCADE_TURNED && !filter;
	for (unsigned port = 0; port < 2; port++) {
		nes.pads[port] = in->device[port] == DEVICE_PAD ? readPad(port) : 0;
		in->pads[port] = fourPlayers ? readPad(port + 2) : 0;
		if (turned) {
			uint8_t const pad = nes.pads[port];
			nes.pads[port] = (pad & 0x0F) | (pad & 0x80 ? 0x20 : 0) | (pad & 0x40 ? 0x10 : 0) | (pad & 0x20 ? 0x40 : 0) | (pad & 0x10 ? 0x80 : 0);
		}
	}
	if (gunPad) {
		// Its A button can't be pressed
		in->pads[0] = readPad(0) & ~0x01;
	}
	if (arcadeSetup.controls == ARCADE_UP_DOWN_FIRST) {
		uint8_t pad = nes.pads[0];
		nes.pads[0] = (uint8_t) ((pad & 0xCC) | (pad >> 4 & 3) | (pad & 3) << 4);
	}
	// The pinball and mahjong panel are read whole, in place of the controllers' reports
	if (arcadeSetup.controls == ARCADE_PINBALL || arcadeSetup.controls == ARCADE_MAHJONG) {
		in->device[0] = in->device[1] = DEVICE_NONE;
	}
	in->mic = in->device[1] == DEVICE_PAD && input_state_cb(1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3);
	if (nes.cart.vs) {
		// Select drops a coin in that player's slot, held a few frames as a coin takes to fall. The
		// cabinet's start buttons report where a pad's Select does.
		for (unsigned port = 0; port < 2; port++) {
			// With a Zapper in the port, its controller still drops the coins
			bool held = (in->device[port] == DEVICE_PAD ? nes.pads[port] : readPad(port)) & 0x04;
			coinFrames[port] = held ? coinFrames[port] + (coinFrames[port] < 0xFF) : 0;
			in->vsCoin[port] = held && coinFrames[port] <= 4;
			nes.pads[port] = (nes.pads[port] & ~0x0C) | (nes.pads[port] & 0x08) >> 1;
		}
		in->vsService = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3);
		in->mic = false;
		// A DualSystem's second board: controllers 3 and 4
		for (unsigned port = 0; nes.dual && port < 2; port++) {
			uint8_t pad = readPad(port + 2);
			bool held = pad & 0x04;
			coinFrames[port + 2] = held ? coinFrames[port + 2] + (coinFrames[port + 2] < 0xFF) : 0;
			sub.input.device[port] = !port && in->device[0] == DEVICE_ZAPPER ? DEVICE_ZAPPER : DEVICE_PAD;
			sub.input.vsCoin[port] = held && coinFrames[port + 2] <= 4;
			sub.pads[port] = (pad & ~0x0C) | (pad & 0x08) >> 1;
			sub.input.vsService = input_state_cb(2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3);
		}
		if (vsSwap == AUTO ? named == 0x05 : vsSwap) {
			uint8_t pad = nes.pads[0];
			nes.pads[0] = nes.pads[1];
			nes.pads[1] = pad;
		}
	}
	if (nes.cart.mapper == CABINET_MAPPER && !nes.cart.vs) {
		// The games use Select, so L3 drops the coin, or presses a store display's Game Select
		bool held = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3);
		coinFrames[0] = held ? coinFrames[0] + (coinFrames[0] < 0xFF) : 0;
		in->vsCoin[0] = held && coinFrames[0] <= 4;
	}
	in->powerPad = 0;
	useSensor((zapperAim == AIM_STICK || zapperAim == AIM_STICK_PAN) && (in->device[0] == DEVICE_ZAPPER || in->device[1] == DEVICE_ZAPPER) ? motionSensor : SENSOR_OFF);
	for (unsigned port = 0; port < 2; port++) {
		switch (in->device[port]) {
		case DEVICE_ZAPPER: {
			// The aim on the shown picture; off it, or with the reload button, at nothing. A touch aims
			// and fires there, and the aim stays a moment after it, while the game looks for the light.
			int x = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X);
			int y = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
			bool away = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) ||
				input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD);
			in->zapperTrigger = input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER) ||
				input_state_cb(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD);
			bool trigger = false, offscreen = false;
			crossShown = aimCrosshair(port, &trigger, &offscreen);
			if (crossShown) {
				in->zapperTrigger = trigger || offscreen;
				away = offscreen;
			}
			if (input_state_cb(port, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED)) {
				touchX = input_state_cb(port, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X);
				touchY = input_state_cb(port, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y);
				touchFrames = 30;
				in->zapperTrigger = true;
			}
			int const one = NES_WIDTH - 2 * cropHorizontal;
			int width = aimScreens() * one, height = NES_HEIGHT - 2 * cropVertical;
			if (touchFrames) {
				touchFrames--;
				crossShown = false;
				in->zapperX = (int16_t) (cropHorizontal + (touchX + 0x7FFF) * width / 0xFFFF);
				in->zapperY = (int16_t) (cropVertical + (touchY + 0x7FFF) * height / 0xFFFF);
			} else if (crossShown) {
				in->zapperX = away ? -1 : (int16_t) (crossX >> 8);
				in->zapperY = away ? -1 : (int16_t) (crossY >> 8);
			} else {
				in->zapperX = away ? -1 : (int16_t) (cropHorizontal + (x + 0x7FFF) * width / 0xFFFF);
				in->zapperY = away ? -1 : (int16_t) (cropVertical + (y + 0x7FFF) * height / 0xFFFF);
			}
			if (nes.dual) {
				// Each board has its gun, and the aim is that of the board whose screen it's on
				bool const beside = width > one && (crossShown ? crossX >> 8 : in->zapperX) >= cropHorizontal + one;
				struct InputConfig* const other = &sub.input;
				other->zapperX = other->zapperY = -1;
				other->zapperTrigger = false;
				if (beside || (screens == SCREENS_SECOND && nes.cart.vsHardware != 6)) {
					other->zapperX = away ? -1 : (int16_t) (in->zapperX - (beside ? one : 0));
					other->zapperY = in->zapperY;
					other->zapperTrigger = in->zapperTrigger;
					in->zapperX = in->zapperY = -1;
					in->zapperTrigger = false;
				}
			}
			break;
		}
		case DEVICE_POWER_PAD:
			in->powerPad = readMat(port);
			break;
		}
	}
	// The paddle's knob follows the mouse across its range
	unsigned mousePort = in->device[0] == DEVICE_PADDLE ? 0 : in->device[1] == DEVICE_PADDLE ? 1 :
		in->expansion == EXPANSION_PADDLE ? 0 : 4;
	if (mousePort < 4) {
		int position = nes.inputState.paddle + input_state_cb(mousePort, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
		nes.inputState.paddle = (uint8_t) (position < 0 ? 0 : position > 255 ? 255 : position);
		in->paddleButton = input_state_cb(mousePort, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT);
	}
	if (in->expansion == EXPANSION_MAT) {
		in->powerPad = readMat(0);
	}
	for (unsigned port = 0; port < 2; port++) {
		if (in->device[port] == DEVICE_MOUSE || in->device[port] == DEVICE_SUBOR_MOUSE) {
			readMouse(port);
			break;
		}
	}
	// The devices kept in the keyboard's place start from nothing as they're plugged in, but go on from a state
	uint8_t const store = !inputUsesStore(&nes) ? 0 : in->expansion == EXPANSION_BARCODE ? 1 : in->device[0] > DEVICE_SUBOR_MOUSE ? in->device[0] : in->device[1];
	if (store != stored) {
		if (stored != STORED_BY_STATE) {
			memset(nes.keys, 0, sizeof(nes.keys));
		}
		stored = store;
	}
	if (in->device[0] == DEVICE_U_FORCE) {
		readUForce();
	} else if (in->device[0] == DEVICE_PIANO) {
		readPiano();
	}
	for (unsigned port = 0; port < 2; port++) {
		if (in->device[port] == DEVICE_RACERMATE) {
			readRacermate(port);
		}
	}
	switch (in->expansion) {
	case EXPANSION_HYPER_SHOT:
		// B runs, A jumps
		in->powerPad = (uint16_t) ((nes.pads[0] & 2) >> 1 | (nes.pads[0] & 1) << 1 | (nes.pads[1] & 2) << 1 | (nes.pads[1] & 1) << 3);
		break;
	case EXPANSION_PUNCHING_BAG:
		in->powerPad = held(0, bagButtons, 8);
		break;
	case EXPANSION_PARTY_TAP:
		in->powerPad = held(0, tapButtons, 3) | held(1, tapButtons, 3) << 3;
		for (int i = 0; i < 6; i++) {
			in->powerPad |= (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_1 + i) != 0) << i;
		}
		break;
	case EXPANSION_PACHINKO:
		readDial();
		break;
	case EXPANSION_BIKE:
		readBike();
		break;
	case EXPANSION_TABLET:
		in->paddleButton = (nes.pads[0] & 1) || input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT);
		readPen();
		break;
	case EXPANSION_VT_DRAWING:
		readPen();
		break;
	}
}

// NSF files: the tune's names and which song plays, picked with the pad
static const struct {
	uint8_t width;
	uint16_t rows[12];
} font[] = {
#include "font.inc"
};

static unsigned songFrames;
static uint8_t lastNsfPad;

static int textWidth(const char* text) {
	int width = 0;
	for (; *text; text++) {
		int c = (unsigned char) *text;
		width += font[c >= 32 && c < 127 ? c - 32 : '?' - 32].width + 1;
	}
	return width;
}

// A line centered at y; characters outside ASCII show as ?
static void drawText(int y, const char* text, uint16_t color, int scale) {
	int x = (NES_WIDTH - textWidth(text)) / 2;
	x = x < 4 ? 4 : x;
	for (; *text; text++) {
		int c = (unsigned char) *text;
		c = c >= 32 && c < 127 ? c - 32 : '?' - 32;
		for (int row = 0; row < 12; row++) {
			for (int bit = 0; bit < font[c].width; bit++) {
				int px = x + bit;
				if ((font[c].rows[row] >> bit) & 1 && px < NES_WIDTH - 4) {
					for (int s = 0; s < scale; s++) {
						video[((y + row) * NES_WIDTH + px) * scale + s] = color;
					}
				}
			}
		}
		x += font[c].width + 1;
	}
}

static void runNsf(void) {
	struct NsfInfo info;
	nsfInfo(&nes, &info);
	// Right and left change the song, A starts it again
	uint8_t pad = nes.pads[0], pressed = pad & ~lastNsfPad;
	lastNsfPad = pad;
	int song = info.song;
	if (pressed & 0x80) {
		song = (song + 1) % info.songs;
	} else if (pressed & 0x40) {
		song = (song + info.songs - 1) % info.songs;
	}
	if (song != info.song || (pressed & 0x01)) {
		nsfSelect(&nes, song);
		songFrames = 0;
		info.song = song;
	}
	nes.pads[0] = 0;
	nesRunFrame(&nes);
	checkOptions();
	songFrames++;
	memset(video, 0, NES_WIDTH * NES_HEIGHT * sizeof(video[0]));
	char line[64];
	drawText(40, info.title, 0xFFFF, 1);
	drawText(60, info.artist, 0xC618, 1);
	drawText(76, info.copyright, 0xC618, 1);
	snprintf(line, sizeof(line), "Song %d of %d", info.song + 1, info.songs);
	drawText(112, line, 0xFFFF, 1);
	unsigned seconds = songFrames / (nes.region == REGION_NTSC ? 60 : 50);
	snprintf(line, sizeof(line), "%u:%02u", seconds / 60, seconds % 60);
	drawText(128, line, 0xC618, 1);
	drawText(184, "Left / Right: song    A: from the start", 0x8410, 1);
	video_cb(video, NES_WIDTH, NES_HEIGHT, NES_WIDTH * sizeof(uint16_t));
	if (nes.audioCount) {
		audio_batch_cb(nes.audioOut, nes.audioCount / 2);
	}
}

// L3: in a Disk System game, the disk swap; on the Datach's reader or a Barcode Battler, a swipe of the next code from
// datach.txt in the system folder, one to a line, or any valid one, as games take a product's barcode
static unsigned barcodeLine;
static bool lastSwipe;
static unsigned diskIndex; // the side in the drive, or the last one that was

static void swipeBarcode(void) {
	bool held = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3);
	bool pressed = held && !lastSwipe;
	lastSwipe = held;
	if (pressed && nes.cart.diskSides) {
		swapDisk();
	}
	bool const battler = nes.input.expansion == EXPANSION_BARCODE;
	if (!pressed || (nes.cart.mapper != 157 && !battler)) {
		return;
	}
	char code[32] = "";
	const char* dir = NULL;
	if (environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir) {
		char path[1024];
		snprintf(path, sizeof(path), "%s/datach.txt", dir);
		FILE* f = fopen(path, "r");
		if (f) {
			// The next line with a code, back to the first after the last
			char line[64], first[32] = "";
			unsigned lines = 0;
			while (fgets(line, sizeof(line), f)) {
				if (line[0] >= '0' && line[0] <= '9') {
					if (!lines) {
						snprintf(first, sizeof(first), "%s", line);
					}
					if (lines++ == barcodeLine) {
						snprintf(code, sizeof(code), "%s", line);
					}
				}
			}
			fclose(f);
			if (lines && !code[0]) {
				memcpy(code, first, sizeof(first));
				barcodeLine = 0;
			}
			barcodeLine++;
		}
	}
	if (!code[0]) {
		// From the console's frame, as every player in netplay has to swipe the same code
		uint32_t seed = (uint32_t) nes.ppu.frame * 1103515245 + 12345;
		for (int i = 0; i < 12; i++) {
			code[i] = (char) ('0' + (seed >> (i + 8)) % 10);
			seed = seed * 1103515245 + 12345;
		}
		code[12] = 0;
	}
	char text[80];
	code[strcspn(code, "\r\n")] = 0;
	snprintf(text, sizeof(text), (battler ? barcodeSend(&nes, code) : datachSwipe(&nes, code)) ? "Barcode %s swiped" : "%s isn't an EAN-13 or EAN-8 barcode", code);
	struct retro_message message = { text, 180 };
	environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
}

// What reading the controls goes by from one frame to the next, so netplay's and run-ahead's repeated
// frames read them alike: how long coins have been held, L3's last press, the disk's side, the next barcode and the aim
enum { CONTROLS = 15, CONTROLS_STATE_SIZE = 8 + CONTROLS * 4 };
static const char controlsMagic[8] = "CONTROL";

static void resetControls(void) {
	memset(coinFrames, 0, sizeof(coinFrames));
	lastSwipe = false;
	barcodeLine = 0;
	touchX = touchY = touchFrames = 0;
	crossX = 128 << 8;
	crossY = 120 << 8;
	stickX = -1;
	stickY = 0;
	motionX = motionY = 0;
	motionLastX = motionLastY = 0;
	diskIndex = fdsSide(&nes) > 0 ? (unsigned) fdsSide(&nes) : 0;
}

static void controlsSave(uint8_t* out) {
	int32_t values[CONTROLS] = { (int32_t) (coinFrames[0] | coinFrames[1] << 8 | coinFrames[2] << 16 | coinFrames[3] << 24),
		lastSwipe, (int32_t) barcodeLine, touchX, touchY, touchFrames, crossX, crossY, stickX, stickY,
		0, 0, motionLastX, motionLastY, (int32_t) diskIndex };
	memcpy(&values[10], &motionX, sizeof(motionX));
	memcpy(&values[11], &motionY, sizeof(motionY));
	_Static_assert(sizeof(controlsMagic) + sizeof(values) == CONTROLS_STATE_SIZE, "the controls' state fits");
	memcpy(out, controlsMagic, sizeof(controlsMagic));
	memcpy(out + sizeof(controlsMagic), values, sizeof(values));
}

static int within(int32_t value, int least, int most) {
	return value < least ? least : value > most ? most : value;
}

static void controlsLoad(const uint8_t* in) {
	int32_t values[CONTROLS];
	memcpy(values, in + sizeof(controlsMagic), sizeof(values));
	for (int i = 0; i < 4; i++) {
		coinFrames[i] = (uint32_t) values[0] >> (i * 8) & 0xFF;
	}
	int const acrossMost = 2 * NES_WIDTH << 8, downMost = NES_HEIGHT << 8;
	lastSwipe = values[1] != 0;
	barcodeLine = (unsigned) values[2];
	touchX = within(values[3], -0x8000, 0x7FFF);
	touchY = within(values[4], -0x8000, 0x7FFF);
	touchFrames = within(values[5], 0, 30);
	crossX = within(values[6], 0, acrossMost);
	crossY = within(values[7], 0, downMost);
	stickX = within(values[8], -1, acrossMost);
	stickY = within(values[9], 0, downMost);
	// fmaxf also turns a damaged state's NaN into a number
	memcpy(&motionX, &values[10], sizeof(motionX));
	memcpy(&motionY, &values[11], sizeof(motionY));
	motionX = fminf(0x7FFF, fmaxf(-0x7FFF, motionX));
	motionY = fminf(0x7FFF, fmaxf(-0x7FFF, motionY));
	motionLastX = within(values[12], -0x7FFF, 0x7FFF);
	motionLastY = within(values[13], -0x7FFF, 0x7FFF);
	diskIndex = nes.cart.diskSides ? (unsigned) within(values[14], 0, nes.cart.diskSides - 1) : 0;
}

// The board's LCD, the picture's shape following it when it changes: a window on the picture, or the
// whole picture shrunk to it (lcdWhole) unless the filter or Shrink to Handheld Screen is off
static bool lcdWhole;

static void checkLcd(void) {
	int width = 0, height = 0;
	bool whole = false;
	if (nes.board->screen) {
		nes.board->screen(&nes, &width, &height, &whole);
	}
	if (whole && (filter || !lcdShrink)) {
		width = height = 0;
		whole = false;
	}
	if (width != lcdWidth || height != lcdHeight || whole != lcdWhole) {
		lcdWidth = width;
		lcdHeight = height;
		lcdWhole = whole;
		struct retro_game_geometry g;
		geometry(&g);
		environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &g);
	}
}

// A DualSystem: both boards' pictures side by side, or one, and their sound mixed
static void runDual(void) {
	static uint16_t screen[COMPOSITE_WIDTH * NES_HEIGHT];
	nesRunFrameDual(&nes, subPicture);
	checkOptions();
	int scale = filter ? COMPOSITE_SCALE : 1;
	int width = (NES_WIDTH - 2 * cropHorizontal) * scale, height = NES_HEIGHT - 2 * cropVertical;
	// The protected DualSystem's second board shows nothing of the game
	int shown = nes.cart.vsHardware == 6 ? SCREENS_MAIN : screens;
	int count = shown == SCREENS_BOTH ? 2 : 1;
	for (int i = 0; i < count; i++) {
		const struct NES* board = (i || shown == SCREENS_SECOND) ? &sub : &nes;
		const uint16_t* picture = board == &sub ? subPicture : nes.frameBuffer;
		if (filter) {
			compositeFrame(filter, false, board->ppu.oddFrame, picture, screen);
		} else {
			for (int p = 0; p < NES_WIDTH * NES_HEIGHT; p++) {
				screen[p] = palette565[picture[p] & 0x1FF];
			}
		}
		for (int y = 0; y < height; y++) {
			memcpy(video + (y * count + i) * width, screen + ((y + cropVertical) * NES_WIDTH + cropHorizontal) * scale,
				width * sizeof(uint16_t));
		}
	}
	if (crossShown) {
		drawCrosshair(width / scale * count, height, cropHorizontal, cropVertical, scale);
	}
	video_cb(video, width * count, height, width * count * sizeof(uint16_t));
	size_t samples = nes.audioCount < sub.audioCount ? nes.audioCount : sub.audioCount;
	for (size_t i = 0; i < samples; i++) {
		nes.audioOut[i] = (int16_t) ((nes.audioOut[i] + sub.audioOut[i]) / 2);
	}
	if (samples) {
		audio_batch_cb(nes.audioOut, samples / 2);
	}
}

// Netplay, once it has saved or loaded a state of this game: then R2 doesn't fast-forward, as the
// other players would have to wait
static bool netplaySeen;

static void checkNetplay(void) {
	int context = RETRO_SAVESTATE_CONTEXT_NORMAL;
	netplaySeen |= environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context) && context == RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY;
}

// R2 held fast-forwards at the frontend's maximum run speed, outside netplay and with a device plugged in
// that has R2 as its throttle, dial or sensor
static void readFastForward(void) {
	static bool held;
	const struct InputConfig* in = &nes.input;
	bool const taken = in->device[0] == DEVICE_U_FORCE || in->device[0] == DEVICE_RACERMATE || in->device[1] == DEVICE_RACERMATE
		|| in->expansion == EXPANSION_PACHINKO || in->expansion == EXPANSION_BIKE;
	bool now = !netplaySeen && !taken && input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2) != 0;
	if (now == held) {
		return;
	}
	held = now;
	struct retro_fastforwarding_override override = { .ratio = -1.0f, .fastforward = now, .notification = true, .inhibit_toggle = now };
	environ_cb(RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE, &override);
}

void retro_run(void) {
	saveBlockSync();
	if (parLoaded) {
		parWriteSave(false);
	}
	input_poll_cb();
	updateKeyboard();
	readDevices();
	readFastForward();
	swipeBarcode();
	if (playingNsf) {
		runNsf();
		return;
	}
	if (inputUsesStore(&nes)) {
		// No keyboard with these
	} else if (nes.board == &boardYuxing || nes.input.expansion == EXPANSION_KEYBOARD
		|| nes.input.expansion == EXPANSION_SUBOR_KEYBOARD || nes.input.expansion == EXPANSION_MAHJONG
		|| nes.input.expansion == EXPANSION_VT_MAHJONG || nes.input.expansion == EXPANSION_VT_KEYPAD) {
		memset(nes.keys, 0, sizeof(nes.keys));
		for (unsigned key = 1; key < RETROK_LAST; key++) {
			if (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, key)) {
				nes.keys[key >> 3] |= 1 << (key & 7);
			}
		}
		if (nes.input.expansion == EXPANSION_VT_MAHJONG) {
			mahjongPad();
		}
		oskForEachDown(pressKey);
	}
	if (nes.dual) {
		runDual();
		return;
	}
	// A frame the frontend won't show (fast-forward, run-ahead) leaves out what only the picture needs,
	// unless a Zapper is looking at it
	int av = RETRO_AV_ENABLE_VIDEO;
	bool const unseen = environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av) && !(av & RETRO_AV_ENABLE_VIDEO);
	nes.skipPixels = unseen && nes.input.device[0] != DEVICE_ZAPPER && nes.input.device[1] != DEVICE_ZAPPER;
	nesRunFrame(&nes);
	for (int extra = 0; fdsFast && extra < 15 && fdsBusy(&nes); extra++) {
		nesRunFrame(&nes);
	}
	nes.skipPixels = false;
	if (nes.input.device[0] == DEVICE_PIANO) {
		playPiano();
	}
	checkOptions();
	checkLcd();
	int left, top, width, height;
	shownArea(&left, &top, &width, &height);
	bool dupe = false;
	if (unseen && environ_cb(RETRO_ENVIRONMENT_GET_CAN_DUPE, &dupe) && dupe) {
		if (nes.audioCount) {
			audio_batch_cb(nes.audioOut, nes.audioCount / 2);
		}
		video_cb(NULL, (unsigned) width, (unsigned) height, NES_WIDTH * sizeof(uint16_t));
		return;
	}
	int scale = 1;
	if (filter) {
		scale = COMPOSITE_SCALE;
		compositeFrame(filter, nes.region != REGION_NTSC, nes.ppu.oddFrame, nes.frameBuffer, video);
	} else {
		convertPicture(video, nes.frameBuffer, NES_WIDTH * NES_HEIGHT);
	}
	if (crossShown) {
		drawCrosshair(NES_WIDTH, NES_HEIGHT, 0, 0, scale);
	}
	// A handheld's text LCD, shown while R is held
	const char* text = nes.board->text ? nes.board->text(&nes) : NULL;
	if (text && input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R)) {
		memset(&video[(NES_HEIGHT - 28) * NES_WIDTH * scale], 0, 18 * NES_WIDTH * scale * sizeof(uint16_t));
		drawText(NES_HEIGHT - 25, text, 0xFFFF, scale);
	}
	if (nes.input.expansion == EXPANSION_VT_MAHJONG && nes.inputState.knob[1]) {
		drawTileMark(scale);
	}
	uint16_t* shown = video + top * NES_WIDTH + left;
	int stride = NES_WIDTH;
	if (filter) {
		// Each line twice, the second dimmed as the scanline
		static uint16_t tall[2 * COMPOSITE_WIDTH * NES_HEIGHT];
		for (int y = 0; y < NES_HEIGHT; y++) {
			compositeRows(scanlines, &video[y * COMPOSITE_WIDTH], &tall[2 * y * COMPOSITE_WIDTH]);
		}
		shown = tall + (2 * top * NES_WIDTH + left) * COMPOSITE_SCALE;
		width *= COMPOSITE_SCALE;
		height *= 2;
		stride = COMPOSITE_WIDTH;
	} else if (lcdWhole) {
		// Rows and columns dropped evenly
		static uint16_t shrunk[NES_WIDTH * NES_HEIGHT];
		for (int y = 0; y < height; y++) {
			const uint16_t* line = &video[y * NES_HEIGHT / height * NES_WIDTH];
			for (int x = 0; x < width; x++) {
				shrunk[y * width + x] = line[x * NES_WIDTH / width];
			}
		}
		shown = shrunk;
		stride = width;
	} else if (lcdTurned()) {
		// A quarter turn anticlockwise: the right column is the top row
		static uint16_t turned[NES_WIDTH * NES_HEIGHT];
		for (int y = 0; y < height; y++) {
			for (int x = 0; x < width; x++) {
				turned[y * width + x] = video[(top + x) * NES_WIDTH + left + height - 1 - y];
			}
		}
		shown = turned;
		stride = width;
	}
	oskDraw(shown, (unsigned) stride, (unsigned) width, (unsigned) height);
	video_cb(shown, (unsigned) width, (unsigned) height, (size_t) stride * sizeof(uint16_t));
	if (nes.audioCount) {
		audio_batch_cb(nes.audioOut, nes.audioCount / 2);
	}
}

// The Disk System's BIOS, from the frontend's system folder; some dumps carry a 16-byte header
static uint8_t fdsBios[0x2000];

static bool loadFdsBios(void) {
	const char* dir = NULL;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) || !dir) {
		return false;
	}
	static const char* names[] = { "disksys.rom", "Disksys.rom", "DISKSYS.ROM" };
	for (int i = 0; i < 3; i++) {
		char path[1024];
		snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
		FILE* f = fopen(path, "rb");
		if (!f) {
			continue;
		}
		fseek(f, 0, SEEK_END);
		long size = ftell(f);
		bool ok = size >= 0x2000 && fseek(f, size - 0x2000, SEEK_SET) == 0 && fread(fdsBios, 1, 0x2000, f) == 0x2000;
		fclose(f);
		if (ok) {
			return true;
		}
	}
	return false;
}

// A .zip or .7z: the game file in it, or a MAME VS. System or PlayChoice-10 set, whose clones may keep
// only their own chips and need the parent set's archive from the same folder. Read with RetroArch's
// own archive code, as arqGBA does; frontends hand archives over by their path (see
// retro_set_environment).
static uint8_t* unpacked;
static char romDir[1024];

static uint8_t* readFile(const char* path, size_t* size) {
	FILE* f = path ? fopen(path, "rb") : NULL;
	if (!f) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long length = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* data = length > 0 ? malloc((size_t) length) : NULL;
	if (data && fread(data, 1, (size_t) length, f) != (size_t) length) {
		free(data);
		data = NULL;
	}
	fclose(f);
	*size = (size_t) length;
	return data;
}

// One file from an archive
static void* archiveRead(const char* archive, const char* name, size_t* size) {
	char inner[4096];
	snprintf(inner, sizeof(inner), "%s#%s", archive, name);
	void* data = NULL;
	int64_t length = 0;
	if (!file_archive_compressed_read(inner, &data, NULL, &length) || length <= 0) {
		free(data);
		return NULL;
	}
	*size = (size_t) length;
	return data;
}

// Every file in an archive, as chips by their CRC
struct Chips {
	struct ArcadeChip* chips;
	int count;
};

static void readChips(const char* archive, struct Chips* out) {
	out->chips = NULL;
	out->count = 0;
	struct string_list* entries = file_archive_get_file_list(archive, NULL);
	if (!entries) {
		return;
	}
	out->chips = calloc(entries->size + 1, sizeof(struct ArcadeChip));
	for (size_t i = 0; out->chips && i < entries->size; i++) {
		size_t size = 0;
		uint8_t* data = archiveRead(archive, entries->elems[i].data, &size);
		if (data) {
			out->chips[out->count++] = (struct ArcadeChip) { (uint32_t) crc32(0, data, (uInt) size), data, size };
		}
	}
	string_list_free(entries);
}

static void freeChips(struct Chips* c) {
	for (int i = 0; i < c->count; i++) {
		free((void*) c->chips[i].data);
	}
	free(c->chips);
	c->chips = NULL;
	c->count = 0;
}

// Other sets' files beside the set's own, each read once while it's built (none if absent)
static struct {
	char name[64];
	struct Chips chips;
} others[64];
static int otherCount;

static const struct ArcadeChip* setChips(const char* set, int* count) {
	static const char* const kinds[] = { "zip", "7z" };
	*count = 0;
	for (int i = 0; i < otherCount; i++) {
		if (!strcmp(others[i].name, set)) {
			*count = others[i].chips.count;
			return others[i].chips.chips;
		}
	}
	if (otherCount == (int) (sizeof(others) / sizeof(others[0]))) {
		return NULL;
	}
	struct Chips* c = &others[otherCount].chips;
	snprintf(others[otherCount++].name, sizeof(others[0].name), "%s", set);
	for (int i = 0; i < 2 && !c->count; i++) {
		char path[1100];
		snprintf(path, sizeof(path), "%s%s.%s", romDir, set, kinds[i]);
		readChips(path, c);
	}
	*count = c->count;
	return c->chips;
}

static bool unpackArchive(const char* path, const uint8_t** data, size_t* size) {
	struct string_list* games = file_archive_get_file_list(path, "nes|fds|unf|unif|nsf");
	if (games && games->size) {
		unpacked = archiveRead(path, games->elems[0].data, size);
		string_list_free(games);
		*data = unpacked;
		return unpacked != NULL;
	}
	string_list_free(games);
	char name[256];
	const char* base = strrchr(path, '/');
	const char* backslash = strrchr(path, '\\');
	base = backslash && (!base || backslash > base) ? backslash : base;
	base = base ? base + 1 : path;
	snprintf(romDir, sizeof(romDir), "%.*s", (int) (base - path), path);
	snprintf(name, sizeof(name), "%s", base);
	char* dot = strrchr(name, '.');
	if (dot) {
		*dot = 0;
	}
	struct Chips own;
	readChips(path, &own);
	unpacked = arcadeBuild(own.chips, own.count, name, setChips, size, &arcadeSetup);
	freeChips(&own);
	while (otherCount) {
		freeChips(&others[--otherCount].chips);
	}
	*data = unpacked;
	return unpacked != NULL;
}

static bool unpack(const struct retro_game_info* game, const uint8_t** data, size_t* size) {
	if (game->path && path_is_compressed_file(game->path)) {
		return unpackArchive(game->path, data, size);
	}
	*data = game->data;
	*size = game->size;
	if (!game->data) {
		unpacked = readFile(game->path, size);
		*data = unpacked;
	}
	return *data != NULL;
}

// Pro Action Replay: the game plugged into it, one of the games beside it in its folder (those whose
// saves are newest first), with its own save, the one it has played on its own. The cartridge keeps
// nothing once the console is off.
static const char* saveFolder(void) {
	const char* dir = NULL;
	return environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir && *dir ? dir : NULL;
}

// The save a frontend gives the game on its own: its name with .srm, in the save folder
static void parSaveFile(const char* game, char* out, size_t size) {
	char base[PAR_NAME];
	snprintf(base, sizeof(base), "%s", game);
	char* dot = strrchr(base, '.');
	if (dot && dot != base) {
		*dot = '\0';
	}
	const char* dir = saveFolder();
	snprintf(out, size, "%s/%s.srm", dir ? dir : parFolder, base);
}

static bool parGameName(const char* name) {
	const char* dot = strrchr(name, '.');
	if (!dot || name[0] == '.' || strstr(name, "[BIOS]") || strlen(name) >= PAR_NAME || !strcmp(name, parSelf)) {
		return false;
	}
	// The cheat cartridges themselves (a Game Genie image's usual names)
	if (strcasestr(name, "game genie") || strcasestr(name, "gamegenie") || strcasestr(name, "action replay")) {
		return false;
	}
	return !strcasecmp(dot, ".nes") || !strcasecmp(dot, ".zip") || !strcasecmp(dot, ".unf") || !strcasecmp(dot, ".unif");
}

struct ParRanked {
	char name[PAR_NAME];
	long long time;
};

static int parNewestFirst(const void* a, const void* b) {
	const struct ParRanked *x = a, *y = b;
	if (x->time != y->time) {
		return x->time > y->time ? -1 : 1;
	}
	return strcasecmp(x->name, y->name);
}

// The file that keeps the Game on Top chosen, as RetroArch forgets a value its list didn't have
static void parChoiceFile(char* out, size_t size) {
	const char* dir = saveFolder();
	arqMigrateFolder(dir ? dir : parFolder, "arq_nes");  // What armNES kept there.
	snprintf(out, size, "%s/arqNES %s.txt", dir ? dir : parFolder, parName());
}

static void parListGames(void) {
	parGameCount = 0;
	DIR* dir = opendir(parFolder);
	struct ParRanked* all = NULL;
	size_t n = 0, room = 0;
	for (struct dirent* e; dir && (e = readdir(dir));) {
		if (!parGameName(e->d_name)) {
			continue;
		}
		if (n == room) {
			room = room ? room * 2 : 256;
			struct ParRanked* grown = realloc(all, room * sizeof(*all));
			if (!grown) {
				break;
			}
			all = grown;
		}
		char file[4096];
		struct stat st;
		snprintf(all[n].name, PAR_NAME, "%s", e->d_name);
		parSaveFile(e->d_name, file, sizeof(file));
		all[n].time = stat(file, &st) ? 0 : (long long) st.st_mtime;
		n++;
	}
	if (dir) {
		closedir(dir);
	}
	if (all) {
		qsort(all, n, sizeof(*all), parNewestFirst);
	}
	for (size_t i = 0; i < n && parGameCount < PAR_CHOICES; i++) {
		snprintf(parGames[parGameCount], PAR_NAME, "%s", all[i].name);
		snprintf(parLabels[parGameCount], PAR_NAME, "%s", all[i].name);
		char* dot = strrchr(parLabels[parGameCount], '.');
		if (dot && dot != parLabels[parGameCount]) {
			*dot = '\0';
		}
		parGameCount++;
	}
	free(all);
	if (!parOption) {
		return;
	}
	size_t v = 0;
	parOption->values[v++] = (struct retro_core_option_value) { "none", "None" };
	for (size_t i = 0; i < parGameCount; i++) {
		parOption->values[v++] = (struct retro_core_option_value) { parGames[i], parLabels[i] };
	}
	parOption->values[v] = (struct retro_core_option_value) { NULL, NULL };
	optionsGive(environ_cb, &options);
	// The choice kept from before, as the frontend may have dropped it
	char file[4096], kept[PAR_NAME] = "";
	parChoiceFile(file, sizeof(file));
	FILE* f = fopen(file, "r");
	if (f) {
		if (fgets(kept, sizeof(kept), f)) {
			kept[strcspn(kept, "\r\n")] = '\0';
		}
		fclose(f);
	}
	for (size_t i = 0; *kept && i < parGameCount; i++) {
		if (!strcmp(kept, parGames[i])) {
			struct retro_variable variable = { "arq_nes_par_game", parGames[i] };
			environ_cb(RETRO_ENVIRONMENT_SET_VARIABLE, &variable);
		}
	}
}

// The Game on Top chosen, if it's one of those listed, else NULL
static const char* parChosen(void) {
	const char* value = optionValue(environ_cb, "arq_nes_par_game");
	for (size_t i = 0; value && i < parGameCount; i++) {
		if (!strcmp(value, parGames[i])) {
			return parGames[i];
		}
	}
	return NULL;
}

// The game's image (a .zip's first NES image), or NULL
static uint8_t* parReadGame(const char* name, size_t* size) {
	char path[4096];
	snprintf(path, sizeof(path), "%s/%s", parFolder, name);
	if (path_is_compressed_file(path)) {
		struct string_list* inner = file_archive_get_file_list(path, "nes|unf|unif");
		uint8_t* data = inner && inner->size ? archiveRead(path, inner->elems[0].data, size) : NULL;
		string_list_free(inner);
		return data;
	}
	return readFile(path, size);
}

// The game on top's battery save: the cartridge's RAM, then the board's own (as the frontend has it
// for the game alone)
static size_t parSaveImage(uint8_t* out) {
	if (!nes.cart.battery || !*parTop) {
		return 0;
	}
	size_t board = 0;
	uint8_t* ram = nes.board->batteryRam ? nes.board->batteryRam(&nes, &board) : NULL;
	if (out) {
		memcpy(out, nes.cart.wram, nes.cart.batterySize);
		if (ram) {
			memcpy(out + nes.cart.batterySize, ram, board);
		}
	}
	return nes.cart.batterySize + (ram ? board : 0);
}

static void parReadSave(void) {
	free(parSaveKept);
	parSaveKept = NULL;
	parSaveSize = parSaveImage(NULL);
	if (!parSaveSize || !(parSaveKept = malloc(parSaveSize))) {
		parSaveSize = 0;
		return;
	}
	size_t size = 0;
	uint8_t* file = readFile(parSave, &size);
	if (file && size >= nes.cart.batterySize) {
		memcpy(nes.cart.wram, file, nes.cart.batterySize);
		size_t board = 0;
		uint8_t* ram = nes.board->batteryRam ? nes.board->batteryRam(&nes, &board) : NULL;
		if (ram && size >= nes.cart.batterySize + board) {
			memcpy(ram, file + nes.cart.batterySize, board);
		}
	}
	free(file);
	parSaveImage(parSaveKept);
}

// Written when it has changed (every 5 seconds, and as the game goes)
static void parWriteSave(bool now) {
	if (!parSaveSize || (!now && ++parSaveFrames < 300)) {
		return;
	}
	parSaveFrames = 0;
	uint8_t* image = malloc(parSaveSize);
	if (!image) {
		return;
	}
	parSaveImage(image);
	if (memcmp(image, parSaveKept, parSaveSize)) {
		FILE* f = fopen(parSave, "wb");
		if (f) {
			fwrite(image, 1, parSaveSize, f);
			fclose(f);
			memcpy(parSaveKept, image, parSaveSize);
		}
	}
	free(image);
}

// Cheat codes for the cheat cartridge from RetroArch's cheat database: its .cht files for the game on top
// (the same title and a region of its, the "(Action Replay)" and "(Game Genie)" files too), each cheat a
// name and its codes joined by +. The Pro Action Replay takes RAM codes ($0000-$7FFF): its own 00AAAAVV,
// AAVV for zero page, and AAAA:VV; the Game Genie ROM codes ($8000 and up): its letters, AAAA:VV and
// AAAA?CC:VV. A cheat whose codes all fit the cartridge goes in the Cheat Code options' lists.
static int cartSlots(void) {
	return parIsGenie ? 3 : 5;
}

static bool isFolder(const char* path) {
	struct stat st;
	return !stat(path, &st) && S_ISDIR(st.st_mode);
}

static bool chtHasNes(const char* folder) {
	char path[4096];
	snprintf(path, sizeof(path), "%s/Nintendo - Nintendo Entertainment System", folder);
	return isFolder(path);
}

// cheat_database_path in the retroarch.cfg in config, ~ for the home folder
static bool chtConfigured(const char* config, char* out, size_t size) {
	char path[4096];
	snprintf(path, sizeof(path), "%s/retroarch.cfg", config);
	FILE* f = fopen(path, "r");
	if (!f) {
		return false;
	}
	char line[4096];
	bool found = false;
	while (!found && fgets(line, sizeof(line), f)) {
		const char* p = line + strspn(line, " \t");
		char* open = strncmp(p, "cheat_database_path", 19) ? NULL : strchr(p, '"');
		char* close = open ? strrchr(open + 1, '"') : NULL;
		if (!close) {
			continue;
		}
		*close = '\0';
		const char* home = getenv("HOME");
		snprintf(out, size, "%s%s", open[1] == '~' && home ? home : "", open[1] == '~' && home ? open + 2 : open + 1);
		found = *out != '\0';
	}
	fclose(f);
	return found;
}

// RetroArch's cheat database: as its configuration says, else where it keeps it by default
static bool chtFolder(char* out, size_t size) {
	const char* home = getenv("HOME");
	const char* xdg = getenv("XDG_CONFIG_HOME");
	const char* system = NULL;
	environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system);
	char configs[5][4096];
	int n = 0;
	if (xdg && *xdg) {
		snprintf(configs[n++], sizeof(configs[0]), "%s/retroarch", xdg);
	}
	if (home) {
		snprintf(configs[n++], sizeof(configs[0]), "%s/.config/retroarch", home);
		snprintf(configs[n++], sizeof(configs[0]), "%s/.var/app/org.libretro.RetroArch/config/retroarch", home);
	}
	snprintf(configs[n++], sizeof(configs[0]), "/storage/.config/retroarch");
	if (system && *system && strrchr(system, '/')) {
		snprintf(configs[n], sizeof(configs[0]), "%.*s", (int) (strrchr(system, '/') - system), system);
		n++;
	}
	for (int i = 0; i < n; i++) {
		if (chtConfigured(configs[i], out, size) && chtHasNes(out)) {
			return true;
		}
	}
	static const char* const defaults[] = { "/tmp/database/cht", "/usr/share/libretro-database/cht", "/usr/share/retroarch/database/cht" };
	for (size_t i = 0; i < sizeof(defaults) / sizeof(*defaults); i++) {
		if (chtHasNes(defaults[i])) {
			snprintf(out, size, "%s", defaults[i]);
			return true;
		}
	}
	for (int i = 0; home && i < 2; i++) {
		snprintf(out, size, i ? "%s/.var/app/org.libretro.RetroArch/config/retroarch/cheats" : "%s/.config/retroarch/cheats", home);
		if (chtHasNes(out)) {
			return true;
		}
	}
	return false;
}

// A No-Intro name's title (before " (") and regions (the first group's)
static void chtName(const char* file, char* title, size_t titleSize, char* regions, size_t regionsSize) {
	snprintf(title, titleSize, "%s", file);
	char* dot = strrchr(title, '.');
	if (dot) {
		*dot = '\0';
	}
	*regions = '\0';
	char* group = strstr(title, " (");
	if (group) {
		*group = '\0';
		snprintf(regions, regionsSize, "%s", group + 2);
		regions[strcspn(regions, ")")] = '\0';
	}
}

// Whether two region lists ("USA, Europe") share one
static bool regionsShare(const char* a, const char* b) {
	if (!*a || !*b) {
		return !*a && !*b;
	}
	char copy[128];
	snprintf(copy, sizeof(copy), "%s", a);
	for (char* r = strtok(copy, ","); r; r = strtok(NULL, ",")) {
		r += strspn(r, " ");
		size_t const length = strlen(r);
		for (const char* at = strstr(b, r); at; at = strstr(at + 1, r)) {
			if ((at == b || at[-1] == ' ' || at[-1] == ',') && (at[length] == '\0' || at[length] == ',')) {
				return true;
			}
		}
	}
	return false;
}

// A cheat's codes as the cartridge takes them; the count, or -1 if one doesn't fit or there are too many
static int cartCodesOf(const char* text, struct Cheat* out) {
	int count = 0;
	while (*text) {
		size_t const length = strcspn(text, "+ ");
		if (length) {
			struct Cheat c;
			bool const ok = nesCheatParse(text, length, &c) && (parIsGenie ? c.address >= 0x8000 : c.address < 0x8000 && c.compare < 0);
			if (!ok || count >= cartSlots()) {
				return -1;
			}
			out[count++] = c;
		}
		text += length;
		text += *text != 0;
	}
	return count ? count : -1;
}

// RetroArch's cheat names keep some HTML entities (&quot;): the characters they stand for
static void cartUnescape(char* s) {
	static const struct { const char* entity; char c; } entities[] = {
		{ "&quot;", '"' }, { "&amp;", '&' }, { "&apos;", '\'' }, { "&#39;", '\'' }, { "&lt;", '<' }, { "&gt;", '>' },
	};
	char* out = s;
	for (const char* in = s; *in;) {
		size_t i = 0;
		size_t const count = sizeof(entities) / sizeof(*entities);
		while (i < count && strncmp(in, entities[i].entity, strlen(entities[i].entity))) {
			i++;
		}
		if (i < count) {
			*out++ = entities[i].c;
			in += strlen(entities[i].entity);
		} else {
			*out++ = *in++;
		}
	}
	*out = '\0';
}

static void cartReadCht(const char* path) {
	FILE* f = fopen(path, "r");
	if (!f) {
		return;
	}
	// A cheat's name comes before its code
	char name[96] = "";
	int named = -1;
	char line[1024];
	while (fgets(line, sizeof(line), f) && cartCheatCount < CART_CHEATS) {
		int index = -1, used = 0;
		char field[16] = "";
		if (sscanf(line, " cheat%d_%15[a-z] =%n", &index, field, &used) < 2 || index < 0) {
			continue;
		}
		char* open = strchr(line, '"');
		char* close = open ? strrchr(open + 1, '"') : NULL;
		if (!close) {
			continue;
		}
		*close = '\0';
		if (!strcmp(field, "desc")) {
			cartUnescape(open + 1);
			snprintf(name, sizeof(name), "%s", open + 1);
			named = index;
			continue;
		}
		if (strcmp(field, "code")) {
			continue;
		}
		struct CartCheat* c = &cartCheats[cartCheatCount];
		c->count = cartCodesOf(open + 1, c->codes);
		if (c->count < 0 || strlen(open + 1) >= sizeof(c->code)) {
			continue;
		}
		bool known = false;
		for (size_t i = 0; i < cartCheatCount && !known; i++) {
			known = !strcmp(cartCheats[i].code, open + 1);
		}
		if (!known) {
			snprintf(c->code, sizeof(c->code), "%s", open + 1);
			snprintf(c->name, sizeof(c->name), "%s", named == index && *name ? name : open + 1);
			cartCheatCount++;
		}
	}
	fclose(f);
}

// The game on top's cheats into the Cheat Code options, and the choices kept for it put back
static void cartListCheats(void) {
	cartCheatCount = 0;
	char folder[4096];
	if (*parTop && chtFolder(folder, sizeof(folder))) {
		char title[PAR_NAME], regions[128];
		chtName(parTop, title, sizeof(title), regions, sizeof(regions));
		snprintf(folder + strlen(folder), sizeof(folder) - strlen(folder), "/Nintendo - Nintendo Entertainment System");
		// The cartridge's own kind of file first
		for (int pass = 0; pass < 2; pass++) {
			DIR* dir = opendir(folder);
			for (struct dirent* e; dir && (e = readdir(dir));) {
				char t[PAR_NAME], r[128];
				chtName(e->d_name, t, sizeof(t), r, sizeof(r));
				bool const own = strstr(e->d_name, parIsGenie ? "(Game Genie)" : "(Action Replay)") != NULL;
				if (own != (pass == 0) || strcasecmp(t, title) || !regionsShare(r, regions)) {
					continue;
				}
				char path[8192];
				snprintf(path, sizeof(path), "%s/%s", folder, e->d_name);
				cartReadCht(path);
			}
			if (dir) {
				closedir(dir);
			}
		}
	}
	for (int k = 0; k < CART_SLOTS; k++) {
		if (!cartCodeOptions[k]) {
			continue;
		}
		size_t v = 0;
		cartCodeOptions[k]->values[v++] = (struct retro_core_option_value) { "none", "None" };
		for (size_t i = 0; i < cartCheatCount; i++) {
			cartCodeOptions[k]->values[v++] = (struct retro_core_option_value) { cartCheats[i].code, cartCheats[i].name };
		}
		cartCodeOptions[k]->values[v] = (struct retro_core_option_value) { NULL, NULL };
	}
	optionsGive(environ_cb, &options);
	// The codes chosen before for this game (None for those it has none for), kept beside the Game on
	// Top choice: after "Game: <its name>", or (as written before) after the choice itself
	if (!*parTop) {
		return;
	}
	const char* chosen[CART_SLOTS] = { NULL };
	char file[4096], line[300];
	parChoiceFile(file, sizeof(file));
	FILE* f = fopen(file, "r");
	bool mine = false;
	for (bool first = true; f && fgets(line, sizeof(line), f); first = false) {
		line[strcspn(line, "\r\n")] = '\0';
		if (first || !strncmp(line, "Game: ", 6)) {
			mine = !strcmp(first ? line : line + 6, parTop);
			continue;
		}
		int k = 0, used = 0;
		if (!mine || sscanf(line, "Code %d: %n", &k, &used) != 1 || !used || k < 1 || k > CART_SLOTS) {
			continue;
		}
		for (size_t i = 0; i < cartCheatCount; i++) {
			if (!strcmp(cartCheats[i].code, line + used)) {
				chosen[k - 1] = cartCheats[i].code;
			}
		}
	}
	if (f) {
		fclose(f);
	}
	for (int k = 0; k < CART_SLOTS; k++) {
		char key[32];
		snprintf(key, sizeof(key), "arq_nes_cart_code_%d", k + 1);
		struct retro_variable variable = { key, chosen[k] ? chosen[k] : "none" };
		environ_cb(RETRO_ENVIRONMENT_SET_VARIABLE, &variable);
	}
}

// The chosen cheats' codes to the cartridge, in order, as far as its slots go
static void cartImport(void) {
	struct Cheat codes[CART_SLOTS];
	uint8_t table[CART_SLOTS][4];
	int n = 0;
	for (int k = 0; k < CART_SLOTS; k++) {
		char key[32];
		snprintf(key, sizeof(key), "arq_nes_cart_code_%d", k + 1);
		const char* value = k < cartSlots() ? optionValue(environ_cb, key) : NULL;
		*cartCodesIn[k] = '\0';
		for (size_t i = 0; value && i < cartCheatCount; i++) {
			const struct CartCheat* c = &cartCheats[i];
			if (strcmp(value, c->code) || n + c->count > cartSlots()) {
				continue;
			}
			snprintf(cartCodesIn[k], sizeof(cartCodesIn[k]), "%s", c->code);
			for (int j = 0; j < c->count; j++, n++) {
				codes[n] = c->codes[j];
				table[n][0] = 0;
				table[n][1] = (uint8_t) (c->codes[j].address >> 8);
				table[n][2] = (uint8_t) c->codes[j].address;
				table[n][3] = c->codes[j].value;
			}
			break;
		}
	}
	genieImport(codes, parIsGenie ? n : 0);
	parImport(table, parIsGenie ? 0 : n);
}

// Whether a Cheat Code option differs from what the cartridge started with
static bool cartCodesChanged(void) {
	for (int k = 0; k < cartSlots(); k++) {
		char key[32];
		snprintf(key, sizeof(key), "arq_nes_cart_code_%d", k + 1);
		const char* value = optionValue(environ_cb, key);
		bool const chosen = value && strcmp(value, "none");
		if (strcmp(chosen ? value : "", cartCodesIn[k])) {
			for (size_t i = 0; chosen && i < cartCheatCount; i++) {
				if (!strcmp(value, cartCheats[i].code)) {
					return true;
				}
			}
			if (!chosen && *cartCodesIn[k]) {
				return true;
			}
		}
	}
	return false;
}

// The codes put in for this game, kept for next time with those of the other games (the most recent
// first, up to CART_GAMES); and the Game on Top choice, on the first line (onTop, or as it was)
enum { CART_GAMES = 1000 };

static void cartKeepChoices(const char* onTop) {
	if (!*parTop) {
		return;
	}
	char file[4096];
	parChoiceFile(file, sizeof(file));
	size_t size = 0;
	uint8_t* read = readFile(file, &size);
	char* old = malloc(size + 1);
	if (old) {
		if (read) {
			memcpy(old, read, size);
		}
		old[size] = '\0';
	}
	free(read);
	FILE* f = fopen(file, "w");
	if (!f) {
		free(old);
		return;
	}
	// The first line, then this game's codes
	char* rest = old ? old + strcspn(old, "\n") : NULL;
	char const keep = rest ? *rest : '\0';
	if (rest) {
		*rest = '\0';
	}
	fprintf(f, "%s\n", onTop ? onTop : old ? old : "");
	int games = 0;
	bool any = false;
	for (int k = 0; k < CART_SLOTS; k++) {
		any = any || *cartCodesIn[k];
	}
	if (any) {
		fprintf(f, "Game: %s\n", parTop);
		for (int k = 0; k < CART_SLOTS; k++) {
			if (*cartCodesIn[k]) {
				fprintf(f, "Code %d: %s\n", k + 1, cartCodesIn[k]);
			}
		}
		games++;
	}
	// The other games' (codes written before under the first line are its game's)
	const char* game = old ? old : "";
	bool copying = old && strcmp(old, parTop) && ++games <= CART_GAMES;
	bool header = false;
	for (char* line = rest && keep ? rest + 1 : NULL; line && *line;) {
		char* end = line + strcspn(line, "\n");
		char const after = *end;
		*end = '\0';
		if (!strncmp(line, "Game: ", 6)) {
			game = line + 6;
			copying = strcmp(game, parTop) && ++games <= CART_GAMES;
			header = false;
		} else if (copying && !strncmp(line, "Code ", 5)) {
			if (!header) {
				fprintf(f, "Game: %s\n", game);
				header = true;
			}
			fprintf(f, "%s\n", line);
		}
		line = after ? end + 1 : NULL;
	}
	fclose(f);
	free(old);
}

// The chosen game under the Pro Action Replay, the console started again with its menu; or none
static bool parPutGame(const char* name) {
	parWriteSave(true);
	free(parSaveKept);
	parSaveKept = NULL;
	parSaveSize = 0;
	*parTop = '\0';
	parAttach(&nes, NULL, 0);
	genieAttach(&nes, NULL, 0);
	size_t size = 0;
	uint8_t* data = name ? parReadGame(name, &size) : NULL;
	cartFree(&nes);
	bool ok = data && nesLoad(&nes, data, size);
	free(data);
	if (!ok) {
		// The cartridge alone: its menu, and nothing to start
		nesLoad(&nes, parImage, parImageSize);
		cartListCheats();
		return false;
	}
	snprintf(parTop, sizeof(parTop), "%s", name);
	// The game's cheats to choose from, and those chosen, in the cartridge as it powers on
	cartListCheats();
	cartImport();
	if (parIsGenie) {
		genieAttach(&nes, parImage, parImageSize);
	} else {
		parAttach(&nes, parImage, parImageSize);
	}
	nesReset(&nes, true);
	parSaveFile(name, parSave, sizeof(parSave));
	parReadSave();
	cartKeepChoices(name);
	return true;
}

static bool isDisk(const uint8_t* data, size_t size) {
	return (size >= 4 && !memcmp(data, "FDS\x1A", 4)) || (size >= 15 && data[0] == 1 && !memcmp(data + 1, "*NINTENDO-HVC*", 14));
}

// Disk sides for the frontend's disk menu; the core also turns to the side the BIOS asks for
static bool setEjectState(bool ejected) {
	if (ejected) {
		int side = fdsSide(&nes);
		diskIndex = side >= 0 ? (unsigned) side : diskIndex;
	}
	fdsInsert(&nes, ejected ? -1 : (int) diskIndex);
	return true;
}

static bool getEjectState(void) {
	return fdsSide(&nes) < 0;
}

static unsigned getImageIndex(void) {
	int side = fdsSide(&nes);
	return side >= 0 ? (unsigned) side : diskIndex;
}

static bool setImageIndex(unsigned index) {
	if (index >= (unsigned) nes.cart.diskSides) {
		return false;
	}
	diskIndex = index;
	if (fdsSide(&nes) >= 0) {
		fdsInsert(&nes, (int) index);
	}
	return true;
}

static unsigned getNumImages(void) {
	return nes.cart.diskSides;
}

static struct retro_disk_control_callback diskControl = {
	setEjectState, getEjectState, getImageIndex, setImageIndex, getNumImages, NULL, NULL,
};

// L3 in a Disk System game: takes the disk out, then puts the next side in
static void swapDisk(void) {
	char text[40];
	if (fdsSide(&nes) >= 0) {
		setEjectState(true);
		snprintf(text, sizeof(text), "Disk out");
	} else {
		diskIndex = (diskIndex + 1) % (unsigned) nes.cart.diskSides;
		setEjectState(false);
		if (nes.cart.diskSides > 2) {
			snprintf(text, sizeof(text), "Disk %u side %c in", diskIndex / 2 + 1, 'A' + diskIndex % 2);
		} else {
			snprintf(text, sizeof(text), "Side %c in", 'A' + diskIndex % 2);
		}
	}
	struct retro_message message = { text, 120 };
	environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
}

// Options changed while running: the picture's shape at once; a cart's solder pads or DIP switches
// restart the game. Carts with them say so once the game looks at them.
static bool jumperNoticed;

static void checkOptions(void) {
	bool updated = false;
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated) {
		const char* top = parLoaded ? parChosen() : NULL;
		bool const genieWanted = optionIs(environ_cb, "arq_nes_game_genie", "On");
		bool const genieChanged = genieWanted != genieOptionWas;
		genieOptionWas = genieWanted;
		genieMissing = genieMissing && genieWanted;
		if (genieChanged && genieWanted != genieOver && !genieMissing && genieOverFits()) {
			if (genieOverPut(genieWanted) || !genieWanted) {
				struct retro_message shown = { genieWanted ? "Game Genie on: the console restarts with its code screen" :
					"Game Genie off: the console restarts", 240 };
				environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &shown);
			}
			showOptions();
		} else if (genieOver && *parTop && cartCodesChanged()) {
			cartImport();
			cartKeepChoices(NULL);
			nesReset(&nes, true);
			struct retro_message shown = { "Game Genie: the console restarts with the codes chosen", 240 };
			environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &shown);
		} else if (parLoaded && *parTop && top && !strcmp(top, parTop) && cartCodesChanged()) {
			parPutGame(top);
			static char text[200];
			snprintf(text, sizeof(text), "%s: the console restarts with the codes chosen", parName());
			struct retro_message shown = { text, 240 };
			environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &shown);
		} else if (parLoaded && strcmp(top ? top : "", parTop)) {
			enum Region before = nes.region;
			char message[300];
			if (parPutGame(top)) {
				const char* dot = strrchr(parTop, '.');
				snprintf(message, sizeof(message), "%s: %.*s on top", parName(), dot ? (int) (dot - parTop) : (int) strlen(parTop), parTop);
			} else {
				snprintf(message, sizeof(message), "%s: no game on top", parName());
			}
			struct retro_message shown = { message, 240 };
			environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &shown);
			setMemoryMaps();
			if (nes.region != before) {
				struct retro_system_av_info av;
				retro_get_system_av_info(&av);
				environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av);
			}
		}
		int oldAspect = aspect, oldVertical = cropVertical, oldHorizontal = cropHorizontal, oldFilter = filter, oldScreens = screens;
		readVideoOptions();
		readSpeedOptions();
		readPaletteOption();
		readInputOptions();
		readSoundOptions();
		if (aspect != oldAspect || cropVertical != oldVertical || cropHorizontal != oldHorizontal || filter != oldFilter ||
			screens != oldScreens) {
			struct retro_game_geometry g;
			geometry(&g);
			environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &g);
		}
		int jumper = optionChoice(environ_cb, "arq_nes_jumper", jumperChoices, 25, -1);
		if (jumper != nes.jumper) {
			nes.jumper = jumper;
			if (nes.hasJumper) {
				nesReset(&nes, true);
			}
		}
	}
	if (nes.hasJumper && !jumperNoticed) {
		jumperNoticed = true;
		showOptions();
		char text[200];
		snprintf(text, sizeof(text), "This cart has solder pads or DIP switches, set to %d%s. Core Options > System > Cart Jumper changes them.",
			jumperSetting(&nes), nes.jumper < 0 && nes.cart.jumper >= 0 ? " for this dump" : "");
		struct retro_message message = { text, 480 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
	}
}

// Where the console's RAM and the cart's work RAM sit, for achievements and cheat searches
static void setMemoryMaps(void) {
	static struct retro_memory_descriptor descriptors[2];
	static struct retro_memory_map map;
	unsigned count = 0;
	descriptors[count++] = (struct retro_memory_descriptor) { RETRO_MEMDESC_SYSTEM_RAM, nes.ram, 0, 0x0000, 0, 0, sizeof(nes.ram), NULL };
	if (nes.cart.wram) {
		// $6000-$7FFF, or the Disk System's $6000-$DFFF
		size_t length = nes.cart.disk ? 0x8000 : 0x2000;
		length = nes.cart.wramSize < length ? nes.cart.wramSize : length;
		descriptors[count++] = (struct retro_memory_descriptor) {
			nes.cart.battery ? RETRO_MEMDESC_SAVE_RAM : 0, nes.cart.wram, 0, 0x6000, 0, 0, length, NULL };
	}
	map.descriptors = descriptors;
	map.num_descriptors = count;
	environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
	bool achievements = true;
	environ_cb(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS, &achievements);
}

// A cheat cartridge's image from a file (in a .zip, its first image), the headerless Game Genie made whole
static uint8_t* cartridgeRead(const char* path, size_t* size) {
	uint8_t* data = NULL;
	if (path_is_compressed_file(path)) {
		struct string_list* inner = file_archive_get_file_list(path, "nes|unh");
		data = inner && inner->size ? archiveRead(path, inner->elems[0].data, size) : NULL;
		string_list_free(inner);
	} else {
		data = readFile(path, size);
	}
	uint8_t* whole = data ? genieImageFrom(data, *size, size) : NULL;
	if (whole) {
		free(data);
		data = whole;
	}
	if (data && !genieIdentify(data, *size)) {
		free(data);
		data = NULL;
	}
	return data;
}

// The Game Genie in the system folder, or NULL
static uint8_t* genieFind(size_t* size) {
	static const char* const names[] = {
		"[BIOS] Game Genie (USA, Europe) (Unl).unh", "[BIOS] Game Genie (USA, Europe) (Unl).zip", "gamegenie.nes",
		"Nintendo - Nintendo Entertainment System/gamegenie.nes", "Game Genie (USA, Europe) (Unl).unh",
	};
	const char* system = NULL;
	environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system);
	for (size_t i = 0; system && *system && i < sizeof(names) / sizeof(*names); i++) {
		char path[8192];
		snprintf(path, sizeof(path), "%s/%s", system, names[i]);
		uint8_t* image = cartridgeRead(path, size);
		if (image) {
			return image;
		}
	}
	return NULL;
}

// Whether the Game Genie fits what's loaded: a cart (or none), not a disk, an NSF, a VS. System game or
// a cheat cartridge loaded as the game
static bool genieOverFits(void) {
	return loaded && !parLoaded && !nes.dual && !nes.cart.disk && !nes.cart.vs && nes.board != &boardNsf;
}

// The Game Genie option: in, with the codes chosen from RetroArch's cheats for the game; or out. The
// console restarts either way. False when it's wanted but not in the system folder.
static bool genieOverPut(bool on) {
	if (!on) {
		if (genieOver) {
			genieAttach(&nes, NULL, 0);
			genieOver = parIsGenie = false;
			*parTop = '\0';
			cartListCheats();
			nesReset(&nes, true);
		}
		return true;
	}
	size_t size = 0;
	uint8_t* image = genieFind(&size);
	genieMissing = !image;
	if (!image) {
		struct retro_message message = { "arqNES: no Game Genie in the system folder ([BIOS] Game Genie (USA, Europe) (Unl).unh "
			"or gamegenie.nes)", 480 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
		return false;
	}
	genieOver = parIsGenie = true;
	snprintf(parTop, sizeof(parTop), "%s", contentName);
	cartListCheats();
	cartImport();
	cartKeepChoices(NULL);
	genieAttach(&nes, image, size);
	free(image);
	nesReset(&nes, true);
	return true;
}

// A state says whether the Game Genie was plugged in, and netplay's host sends its own as a player joins
// (and again if they drift apart): loading one plugs this side's Game Genie in or out to match, leaving
// the option as it was. Each side needs it in its own system folder. Not for a cheat cartridge loaded as the
// game, whose state is its own.
static void genieFollowState(const uint8_t* data, size_t size) {
	size_t const need = nesStateSize(&nes);
	bool const wanted = size >= need && data[need - genieStateSize()] != 0;
	if (wanted == genieOver || parLoaded || (wanted && (genieMissing || !genieOverFits()))) {
		return;
	}
	if (genieOverPut(wanted)) {
		struct retro_message message = { wanted ? "Game Genie on, as the state has it" : "Game Genie off, as the state has it", 240 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
	}
}

// The console with no cartridge (started with no game): NROM whose program spins at $C000, the screen
// left off
static const uint8_t* noCartridge(size_t* size) {
	enum { PRG = 0x4000, SIZE = 16 + PRG + 0x2000 };
	static uint8_t image[SIZE];
	static const uint8_t header[16] = { 'N', 'E', 'S', 0x1A, 1, 1 };
	memcpy(image, header, sizeof(header));
	uint8_t* prg = image + 16;
	prg[0] = 0x4C; // JMP $C000
	prg[1] = 0x00;
	prg[2] = 0xC0;
	for (int v = PRG - 6; v < PRG; v += 2) {
		prg[v] = 0x00;
		prg[v + 1] = 0xC0;
	}
	*size = SIZE;
	return image;
}

bool retro_load_game(const struct retro_game_info* game) {
	netplaySeen = false;
	bool const empty = !game || (!game->data && !game->path);
	genieMissing = false;
	const char* contentPath = empty || !game->path ? "" : game->path;
	snprintf(contentName, sizeof(contentName), "%s", strrchr(contentPath, '/') ? strrchr(contentPath, '/') + 1 : contentPath);
	enum retro_pixel_format format = RETRO_PIXEL_FORMAT_RGB565;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
		return false;
	}
	giveDescriptors();

	nesInit(&nes);
	nes.audioOut = audio;
	nes.audioCapacity = sizeof(audio) / sizeof(audio[0]);
	const uint8_t* data;
	size_t size;
	free(unpacked);
	unpacked = NULL;
	arcadeSetup = (struct ArcadeSetup) { ARCADE_PADS, OPCODE_SWAP_NONE };
	if (empty) {
		data = noCartridge(&size);
	} else if (!unpack(game, &data, &size)) {
		struct retro_message message = { "arqNES: no game in this .zip, or not all of a MAME set's chips", 360 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
		return false;
	}
	// No-Intro's headerless Game Genie, made whole
	size_t wholeSize = 0;
	uint8_t* whole = genieImageFrom(data, size, &wholeSize);
	if (whole) {
		free(unpacked);
		unpacked = whole;
		data = whole;
		size = wholeSize;
	}
	// A cheat cartridge (a Pro Action Replay or a Game Genie): the game on top is one beside it
	parAttach(&nes, NULL, 0);
	genieAttach(&nes, NULL, 0);
	parIsGenie = genieIdentify(data, size);
	parLoaded = parIsGenie || parIdentify(data, size);
	*parTop = '\0';
	// The game's folder: the games for Game on Top, and where the cheat choices go without a save folder
	const char* slash = strrchr(contentPath, '/');
	snprintf(parFolder, sizeof(parFolder), "%.*s", slash ? (int) (slash - contentPath) : 1, slash ? contentPath : ".");
	if (parLoaded) {
		free(parImage);
		parImageSize = 0;
		if ((parImage = malloc(size))) {
			memcpy(parImage, data, size);
			parImageSize = size;
		}
		snprintf(parSelf, sizeof(parSelf), "%s", contentName);
		parListGames();
	}
	if (isDisk(data, size)) {
		if (!loadFdsBios()) {
			struct retro_message message = { "arqNES: Disk System games need disksys.rom in the system folder", 360 };
			environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
			return false;
		}
		nes.fdsBios = fdsBios;
		diskIndex = 0;
		environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &diskControl);
	}
	nes.jumper = optionChoice(environ_cb, "arq_nes_jumper", jumperChoices, 25, -1);
	jumperNoticed = false;
	nes.exactPpu = optionIs(environ_cb, "arq_nes_ppu", "Exact");
	nes.dotPpu = optionIs(environ_cb, "arq_nes_ppu", "Balanced");
	nesInit(&sub);
	sub.exactPpu = nes.exactPpu;
	sub.dotPpu = nes.dotPpu;
	nes.powerRam = sub.powerRam = optionChoice(environ_cb, "arq_nes_power_ram", powerRamChoices, 4, POWER_RAM_MOSTLY_00);
	nes.powerClock = sub.powerClock = optionIs(environ_cb, "arq_nes_power_alignment", "Alternate") ? 2 : 0;
	nes.emulatorRules = sub.emulatorRules = optionChoice(environ_cb, "arq_nes_emulator_rules", emulatorRulesChoices, 3, EMULATOR_RULES_AUTO);
	sub.audioOut = subAudio;
	sub.audioCapacity = sizeof(subAudio) / sizeof(subAudio[0]);
	memset(subPicture, 0, sizeof(subPicture));
	if (parLoaded) {
		nesFree(&sub);
		if (!parPutGame(parChosen())) {
			static char text[200];
			snprintf(text, sizeof(text), "%s: pick the game plugged into it in Core Options > System > Game on Top", parName());
			struct retro_message message = { text, 480 };
			environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
		}
		if (!nes.board) {
			return false;
		}
	} else if (!nesLoadDual(&nes, &sub, vsShared, data, size)) {
		nesFree(&sub);
		if (!nesLoad(&nes, data, size)) {
			if (nes.cart.mapper || nes.cart.prgSize) {
				struct retro_message message = { "arqNES: this game's board isn't supported yet", 360 };
				environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
			}
			return false;
		}
	}
	loaded = true;
	// A VT32's XOR is its board's, set as it reset
	if (arcadeSetup.opcodeSwap != OPCODE_SWAP_NONE) {
		nes.cpu.opcodeSwap = arcadeSetup.opcodeSwap;
	}
	genieOptionWas = optionIs(environ_cb, "arq_nes_game_genie", "On");
	if (genieOptionWas && genieOverFits()) {
		genieOverPut(true);
	} else if (!parLoaded) {
		// The Cheat Code options empty, with no cheat cartridge
		*parTop = '\0';
		cartListCheats();
	}
	readVideoOptions();
	int vsPpu = optionChoice(environ_cb, "arq_nes_vs_ppu", vsPpuChoices, 11, -1);
	if (nes.cart.vs && vsPpu >= 0) {
		nes.cart.vsPpu = sub.cart.vsPpu = (uint8_t) vsPpu;
	}
	int region = optionChoice(environ_cb, "arq_nes_region", regionChoices, 4, -1);
	if (region >= 0 && region != (int) nes.region) {
		nesSetRegion(&nes, region);
		if (nes.dual) {
			nesSetRegion(&sub, region);
			nesResetDual(&nes, true);
		} else {
			nesReset(&nes, true);
		}
	}
	readSpeedOptions();
	readPaletteOption();
	readInputOptions();
	readSoundOptions();
	setMemoryMaps();
	playingNsf = nes.board == &boardNsf;
	songFrames = 0;
	lastNsfPad = 0;
	resetControls();
	loaded = true;
	size_t boardRam;
	// The game on top keeps its save itself (parWriteSave)
	if (!parLoaded && boardBatteryRam(&boardRam) && (saveBlock = malloc(nes.cart.batterySize + boardRam))) {
		saveBlockIn = true;
		saveBlockSync();
		saveBlockIn = false;
	}
	showOptions();
	return true;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info* info, size_t num) {
	(void) type;
	(void) info;
	(void) num;
	return false;
}

void retro_unload_game(void) {
	useSensor(-1);
	keyPagesUse(KEYPAGES_NONE);
	lcdWidth = lcdHeight = 0;
	lcdWhole = false;
	if (parLoaded) {
		parWriteSave(true);
	}
	if (parLoaded || genieOver) {
		parAttach(&nes, NULL, 0);
		genieAttach(&nes, NULL, 0);
		parLoaded = genieOver = parIsGenie = false;
		*parTop = '\0';
	}
	if (loaded) {
		if (nes.dual) {
			nesFree(&sub);
		}
		nesFree(&nes);
		free(unpacked);
		unpacked = NULL;
		free(saveBlock);
		saveBlock = NULL;
		loaded = false;
		showOptions();
	}
}

unsigned retro_get_region(void) {
	return nes.region == REGION_NTSC ? RETRO_REGION_NTSC : RETRO_REGION_PAL;
}

// A DualSystem's state: both boards', then the RAM they share, the second's last picture and the one
// it's drawing (its frames run out of step with the main board's)
static size_t machineStateSize(void) {
	return nes.dual ? nesStateSize(&nes) + nesStateSize(&sub) + sizeof(vsShared) + 2 * sizeof(subPicture) : nesStateSize(&nes);
}

// The controls' part comes after the machine's, and the on-screen keyboard's last, whether or not the game has one
size_t retro_serialize_size(void) {
	return loaded ? machineStateSize() + CONTROLS_STATE_SIZE + OSK_STATE_SIZE : 0;
}

bool retro_serialize(void* data, size_t size) {
	checkNetplay();
	if (!loaded || size < retro_serialize_size()) {
		return false;
	}
	size = machineStateSize();
	controlsSave((uint8_t*) data + size);
	oskSave((uint8_t*) data + size + CONTROLS_STATE_SIZE);
	if (!nes.dual) {
		return nesSaveState(&nes, data, size);
	}
	size_t first = nesStateSize(&nes), second = nesStateSize(&sub);
	memcpy((uint8_t*) data + first + second, vsShared, sizeof(vsShared));
	memcpy((uint8_t*) data + first + second + sizeof(vsShared), subPicture, sizeof(subPicture));
	memcpy((uint8_t*) data + first + second + sizeof(vsShared) + sizeof(subPicture), sub.frameBuffer, sizeof(subPicture));
	return nesSaveState(&nes, data, first) && nesSaveState(&sub, (uint8_t*) data + first, second);
}

static bool loadState(const uint8_t* data, size_t size) {
	// One board's state checks its own size (1.1's are a little shorter). A state loaded before the
	// first frame keeps its own save RAM, as it does in one block; one refused leaves the save alone.
	if (!nes.dual) {
		genieFollowState(data, size);
		bool const ok = nesLoadState(&nes, data, size);
		saveBlockIn |= ok;
		return ok;
	}
	if (size < machineStateSize()) {
		return false;
	}
	saveBlockIn = true;
	size_t first = nesStateSize(&nes), second = nesStateSize(&sub);
	if (!nesLoadStateDual(&nes, &sub, data, first, second)) {
		return false;
	}
	memcpy(vsShared, data + first + second, sizeof(vsShared));
	memcpy(subPicture, data + first + second + sizeof(vsShared), sizeof(subPicture));
	memcpy(sub.frameBuffer, data + first + second + sizeof(vsShared) + sizeof(subPicture), sizeof(subPicture));
	return true;
}

bool retro_unserialize(const void* data, size_t size) {
	checkNetplay();
	if (!loaded || !data) {
		return false;
	}
	// The keyboard's part, which older states don't have: found from the end, as a Game Genie changes the
	// length of the rest
	const uint8_t* keyboard = data;
	size_t const keyboardSize = size >= OSK_STATE_SIZE && !memcmp(keyboard + size - OSK_STATE_SIZE, "OSK", 3) ? OSK_STATE_SIZE : 0;
	size -= keyboardSize;
	keyboard += size;
	// The controls' part, which 1.10's and older don't have either
	const uint8_t* controls = NULL;
	if (size >= CONTROLS_STATE_SIZE && !memcmp(keyboard - CONTROLS_STATE_SIZE, controlsMagic, sizeof(controlsMagic))) {
		size -= CONTROLS_STATE_SIZE;
		controls = keyboard - CONTROLS_STATE_SIZE;
	}
	// A state from before version 2 has another size too, the one its build gave for this game
	uint8_t* const upgraded = nesStateUpgrade(&nes, data, &size);
	bool const ok = loadState(upgraded ? upgraded : data, size);
	free(upgraded);
	if (ok) {
		offerKeyboard();
		stored = STORED_BY_STATE;
		oskLoad(keyboard, keyboardSize);
		if (controls) {
			controlsLoad(controls);
		} else {
			resetControls();
		}
	}
	return ok;
}

void retro_cheat_reset(void) {
	nesCheatClear(&nes);
}

void retro_cheat_set(unsigned index, bool enabled, const char* code) {
	(void) index;
	if (enabled && code && !nesCheatAdd(&nes, code)) {
		static char full[80];
		snprintf(full, sizeof(full), "arqNES: too many cheats are on (it takes %d codes)", MAX_CHEATS);
		struct retro_message message = { nes.cheatCount == MAX_CHEATS ? full : "arqNES: a cheat code wasn't understood", 180 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
	}
}

void* retro_get_memory_data(unsigned id) {
	switch (id) {
	case RETRO_MEMORY_SAVE_RAM:
		// The game on top under a Pro Action Replay keeps its own save
		if (parLoaded) {
			return NULL;
		}
		// A disk's save is the disk
		if (loaded && nes.cart.disk) {
			return nes.cart.disk;
		}
		if (saveBlock) {
			return saveBlock;
		}
		return loaded && nes.cart.battery ? nes.cart.wram : NULL;
	case RETRO_MEMORY_SYSTEM_RAM:
		return nes.ram;
	default:
		return NULL;
	}
}

size_t retro_get_memory_size(unsigned id) {
	switch (id) {
	case RETRO_MEMORY_SAVE_RAM:
		if (parLoaded) {
			return 0;
		}
		if (loaded && nes.cart.disk) {
			return (size_t) nes.cart.diskSides * nes.cart.diskSideSize;
		}
		size_t boardRam = 0;
		if (saveBlock) {
			boardBatteryRam(&boardRam);
		}
		return loaded && nes.cart.battery ? nes.cart.batterySize + boardRam : 0;
	case RETRO_MEMORY_SYSTEM_RAM:
		return sizeof(nes.ram);
	default:
		return 0;
	}
}
