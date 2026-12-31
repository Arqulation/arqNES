# arqNES

An NES and Famicom libretro core, with its own standalone app, for ARM and x86 handhelds.

arqNES aims to be accurate in everything a game shows and plays, and fast enough for low-power
chips. Its PPU follows TriCNES, its APU and DMA were written from hardware notes (`docs/notes/`), and
most of its cartridge boards beyond the common ones come from FCEUmm. See Credits for the full list.

It has three PPU models. Fast, the default, leaves the most headroom. Balanced and Exact pass every
one of AccuracyCoin's 147 tests: Balanced at under twice Fast's cost, Exact cycle for cycle, for
desktops.

## Legal

- **Your own games.** arqNES comes with no games and doesn't download any. Play only games you own,
  dumped from your own cartridges or bought legally. arqNES doesn't support or promote piracy.
- **Nothing is shared in netplay.** Each player needs their own copy of the game, and of the Disk
  System BIOS for disk games.
- **Not Nintendo.** arqNES is an independent project, not affiliated with or endorsed by Nintendo.
  Nintendo Entertainment System, Famicom, Famicom Disk System, VS. System and PlayChoice-10 are
  trademarks of Nintendo, and the Disk System BIOS is Nintendo's copyright.

## What it runs

- NES and Famicom games: `.nes` (iNES and NES 2.0) and `.unf`/`.unif`, with hundreds of mappers,
  including unlicensed boards and multicarts. Carts with solder pads or DIP switches that pick their
  menu or language get the Cart Jumper option.
- Famicom Disk System games (`.fds`), with `disksys.rom` in the frontend's system folder. The core
  changes sides by itself, taking the disk out and putting the next side in for a game that waits for
  that. For a game it misses, or with Disk Side Changes on Manual, L3 takes the disk out and then puts the next
  side in, as does the frontend's disc menu.
- VS. System and PlayChoice-10 arcade games, from MAME's `.zip` or `.7z` sets (a clone finds its
  parent beside it), with each board's PPU colors, protection chips, coins and DIP switches. A
  DualSystem's two boards run together, their screens side by side (one with light guns has the aim go
  across both). The arqNES app opens these sets.
  In RetroArch, use the `arq_nes_arcade` core for them (see Building).
- MAME's other NES-based arcade sets, the same way: the multigame cabinets, the FamicomBox and
  FamicomStation, the store display units and the bootleg boards. L3 drops a coin, or presses a store
  display's Game Select, and the DIP switches are in the options (the FamicomBox's switch 8 is
  turned over, so that all off is its coin mode).
- MAME's V.R. Technology VT02, VT03, VT09 and VT369 plug-and-play sets, the same way. The pinball's
  plunger is Down (hold, then let go) and its flippers B or Left and A or Right. The mahjong panel is
  on the keyboard with Game Focus on: tiles A-N on their letters, Kan left Ctrl, Pon left Alt, Chi
  Space, Reach left Shift, Ron Z; Start and Select stay on the controller. L3 opens it on the screen. Or the controller plays it
  all: Left and Right mark a tile, A plays it, B is Pon, Y Chi, X Kan, L Reach and R Ron. A drawing
  pad's pen is the mouse (its button presses the tip), a touch, or the D-pad with Y held to draw; hold
  R to see that handheld's text display. RetroArch's netplay carries only the controller's controls.
- NSF music files, with a small player.
- Cheat cartridges, run as themselves:
  - The Game Genie option plugs the Game Genie in between the console and any cart game you load,
    so its code screen comes first. The core finds it in the system (BIOS) folder:
    `[BIOS] Game Genie (USA, Europe) (Unl).unh` or `gamegenie.nes`. The game stays the one you
    loaded, so its saves, save states and RetroArch's cheat lookup work as usual. Started with no
    game (RetroArch's Start Core), the core is a console with no cartridge, or the Game Genie alone
    with the option on. In netplay, a player who joins gets the host's Game Genie setting for the
    session (their own saved setting stays as it was); each player needs the Game Genie in their own
    system folder.
  - Or load a cheat cartridge's ROM itself and pick the game plugged into it with Game on Top (from
    the same folder, most recently played first). The game on top keeps its own save under its own
    name.
  - Cheat Code 1 to 5 (3 on the Game Genie) enter cheats for the game from RetroArch's cheat database
    (its `cheat_database_path`, or where RetroArch keeps it), as if typed on the cartridge's screen,
    and they're kept for each game. The Pro Action Replay takes RAM codes (its `00AAAAVV`, `AAVV`,
    and `AAAA:VV`); the Game Genie takes ROM codes (its letters, and `AAAA:VV` or `AAAA?CC:VV` for
    $8000 and up).
  - Datel's Pro Action Replay (the three dumps of its ROM: v1.0, v1.1 and v1.2, Europe). Its screen
    takes up to five codes (`00AAAAVV`: an address and the value it keeps there each frame; B raises
    the digit under the cursor, A lowers it, Start runs the game) and its trainer finds new ones: Reset
    brings its menu back with what it has learnt, as on the console. Its RAM is lost when the console
    is off, as on the hardware.
  - The Game Genie (No-Intro's `[BIOS] Game Genie (USA, Europe) (Unl).unh`, its 4 KB program alone, the
    pattern tables its gates make built as NESdev describes them; or the image FCEUX and Mesen take,
    `gamegenie.nes`). Its screen takes three codes of six or eight letters; Start runs the game, and the codes stay until the console is off (Reset
    starts the game again with them, as on the hardware), including the bus conflicts some codes rely
    on (NESdev, Game Genie).
- Games inside `.zip` and `.7z` archives. RetroArch unpacks them, so achievements recognize the game.

Up to 1.5, armNES also ran Watara Supervision and Gamate games. They're now in
[arqMOS](https://github.com/Arqulation/arqMOS), which plays them exactly as armNES did.

## Controls

| Button | What it does |
| --- | --- |
| A, B, Select, Start, D-pad | The controller's own; Select also puts in a coin on VS. System games |
| X, Y | Turbo A, turbo B, once every Turbo Button Period |
| R | Zapper trigger, when it aims with the right stick |
| L | Zapper trigger off the screen, when it aims with the right stick |
| R2 | Fast-forward while held, unless a device below uses it |
| L2 | Zapper fine aim: the further it's pulled, the slower the crosshair moves |
| R3 | Zapper: centers the crosshair; with Zapper Motion, how the device is held becomes the middle |
| L3 | On Disk System games, takes the disk out, then puts the next side in; VS. System service button; on the other arcade cabinets, a coin or the display's Game Select; on controller 2, the Famicom's microphone; on Datach games and with a Barcode Battler, a barcode swipe (the codes in `datach.txt` in the system folder, one to a line, or random ones) |
| Left stick | The D-pad too, unless Left Stick as D-Pad is off |

Plug in a Zapper, Taito paddle or Power Pad through the frontend's controller port types. With
Auto, the default, a game whose NES 2.0 header names one gets it, and Controller always plugs in a
pad. The Zapper aims with a light gun or mouse pointer, a mouse-moved crosshair, or the right stick,
and a touch screen aims and fires wherever it's touched. Zapper Motion (off by default) adds the
device's motion on top of the right stick: turning it with the gyroscope or tilting it with the
accelerometer, across the whole screen or for fine aim. Players 3 and 4 use the NES Four Score or
the Famicom's adapter; the Famicom's expansion port also takes the paddle, the Power Pad and the
Famicom keyboard, and the devices that came with single games:

| Device | Controls |
| --- | --- |
| Subor Keyboard, Mahjong Panel | Your keyboard, with Game Focus on (the panel's calls are Ctrl, Alt, Space, Shift and Z), or the on-screen one |
| Hyper Shot | B runs and A jumps, on controllers 1 and 2 |
| Punching Bag | B and A jab, L and R hook, Up is a straight, Down the body, Left and Right move |
| Party Tap | B, A and R on controllers 1 and 2, or keys 1 to 6 |
| Pachinko Dial | R2, the right stick pushed right, or the mouse |
| Drawing Tablet | A touch, the mouse with its button, or the D-pad with Y is the stylus; A or the right mouse button is the bar, which draws |
| Motorcycle | Left and Right steer, A or R2 is the throttle (R with A for turbo), B brakes, L changes gear, Down lifts the wheel |
| Barcode Battler | L3 swipes a barcode |

With no keyboard at hand, L3 opens the game's own on the screen: the Famicom's, the Subor's, a learning
computer's or the mahjong panel (R3 in a Disk System game, where L3 changes the disk). Each stick moves over
half of it and L2 and R2 type, or the D-pad and A do. Y holds a key down, for Shift and the like, X deletes,
Start enters, and L and R change pages. Without sticks, set Two-Thumb Typing to Buttons: the D-pad moves over
the left half, A, B, X and Y over the right, and L and R type. On a touch screen, touch the keys. The game
doesn't see controller 1 while it's open, and L3 closes it again. Two taps on Shift hold it until the next,
and R3 or the arrow in the corner moves the keyboard to the picture's other end (R3 not in a Disk System game).
While Shift is held, the keys show what they type with it; on the Famicom's, YEN is the yen sign.

Some learning computer cartridges start their typing programs when they find a keyboard, as Auto gives
them, and a game for the controller when they don't: set the port to None for that.

A Mouse or Subor Mouse can go in either controller port: your mouse, or the D-pad or right stick with A
and B. On Auto, a game made for a mouse in the first port has the controller there until you move or click
your mouse, and gets it back when you press a button. Some look for a mouse only as they start: move
it, then restart the game. The ports also take:

| Device | Controls |
| --- | --- |
| RacerMate Bike | R2 or A pedals; Start is F1, Select F2 (display), Y F3 (set), B reset, Up and Down + and -. For two riders, put a bike in port 2 as well and set Race Against to 2nd CompuTrainer in the F3 menu |
| U-Force (port 1) | A hand at each sensor: L, Up, Left and Down the left column, R, A and B the right, X or L2 the top one, R2 the bottom one |
| Miracle Piano (port 1) | A MIDI keyboard set as the frontend's MIDI input, or your computer's: Z to M and Q to P two octaves and more, space the pedal, F1 to F8 the piano's buttons. The piano's own sound goes to the frontend's MIDI output. Controller 1 stands in for the game's controller in port 2 |

## Options

The menu shows only the options that do something for the game loaded: the VS. System category only
for arcade games (the multigame cabinets and hotel boxes show just their DIP switches), Disk System Fast Loading only for disks, Disk Side Changes only for those with more than one side, Cart Jumper only for carts that have one,
the cart sound options only for carts with their own sound chip (and each voice's only for its chip),
the on-screen keyboard's only with a keyboard or mahjong panel, the Zapper options only with a
Zapper plugged in (the motion ones only with Zapper Motion on), and the layer and channel switches
only with Layer Selection or Channel Selection on.

| Category | Option | Values (default first) |
| --- | --- | --- |
| System | Region | Auto (from the header), NTSC, PAL, Dendy |
| | PPU Accuracy (applies when a game is loaded) | Fast, Balanced, Exact |
| | Overclock | Off, 2x, 3x or 4x between frames, 2x or 3x after the picture |
| | Power-On RAM (applies when a game is loaded) | Mostly $00, All $FF, Runs of $00 and $FF, All $00 (real consoles differ; a few games only start with some of these) |
| | Emulator Compatibility (applies when a game is loaded) | Auto, Off, On (for translations and hacks made to run on emulators; Auto knows the games that need it) |
| | Power-On Alignment (applies when a game is loaded) | Standard, Alternate (how the PPU's clock lines up with the CPU's on an NTSC console; clears a line that a few games draw wrong now and then, but can bring one out in others) |
| | Disk System Fast Loading | Off, On (up to 16 times as fast while the drive reads or writes) |
| | Disk Side Changes | Auto (turns the disk over when the game asks), Manual (L3, as on the console) |
| | Game Genie (restarts the console) | Off, On (the Game Genie from the system folder, between the console and the game) |
| | Game on Top (restarts the console) | With a Pro Action Replay or Game Genie loaded as the game: None, or a game from the same folder (most recently played first, up to 126) |
| | Cheat Code 1 to 5 (restarts the console) | With the Game Genie option, or a cheat cartridge and a game on top: None, or one of RetroArch's cheats for the game that fits the cartridge (up to 126), kept for each game |
| | Cart Jumper (restarts the console) | Auto (the setting known for the dump), 0 to 23 |
| Video | Palette (without the filter, which makes its own colors) | arqNES NTSC (decoded from the video signal), 23 measured or tuned palettes from FCEUmm's set, Custom |
| | NTSC/PAL Filter | Off, Composite, S-Video (not used on arcade boards, whose PPU outputs RGB) |
| | Scanlines (with the filter) | Off, Light, Medium, Dark |
| | Sprite Limit | 8 per line, No limit (games still see the console's limit) |
| | Aspect Ratio | 4:3, Console pixels (8:7), Square pixels |
| | Crop Top and Bottom | 8, then 0, 4, 12, 16 pixels |
| | Crop Sides | 0, 4, 8, 12, 16 pixels |
| | Layer Selection | Off, On (shows the switches below; Off shows everything) |
| | Background, Sprites in Front, Sprites Behind the Background | Shown, Hidden |
| Audio | Console Sound | NES (90 Hz high-pass, 14 kHz low-pass), Famicom (37 Hz high-pass only) |
| | Pulse 1, Pulse 2, Triangle, Noise, DMC (Samples) and Cart Sound Volume | 100%, 0% to 90% in tenths |
| | The same channels' Position | Center, Left to Right in quarters |
| | Each voice of the cart's sound chip: VRC6 Pulse 1, 2 and Sawtooth; VRC7 FM 1 to 6; Sunsoft 5B Square A, B and C; Namco 163 Wave 1 to 8; MMC5 Pulse 1, 2 and PCM (Samples) | Volume and Position as above, on top of Cart Sound Volume |
| | Channel Selection | Off, On (shows the switches below; Off plays everything) |
| | Pulse 1, Pulse 2, Triangle, Noise, DMC (Samples), Cart Sound, and each voice of the cart's sound chip | On, Off (a channel keeps its volume for when it's back on) |
| Input | On-Screen Keyboard | On, Off |
| | Two-Thumb Typing | Sticks, Buttons |
| | Keyboard Typing Buttons | Auto, L and R, L2 and R2 |
| | Keyboard Opacity | 50%, 10% to 100% |
| | Keyboard Position | Bottom, Top (a mahjong panel opens at the top) |
| | Turbo Button Period | 4 frames, Off, 2 to 120 frames |
| | Allow Opposing Directions | Off, On |
| | Left Stick as D-Pad | On, Off |
| | 4 Players | Auto (from an NES 2.0 header), Off, Four Score, Famicom adapter |
| | Famicom Expansion Port | Auto (from an NES 2.0 header), None, Paddle, Power Pad, Keyboard, Subor Keyboard, Hyper Shot, Punching Bag, Party Tap, Pachinko Dial, Mahjong Panel, Drawing Tablet, Motorcycle, Barcode Battler |
| Zapper | Zapper Input | Right stick (moves), Right stick (points), Light gun, Mouse; touch always aims and fires |
| | Zapper Sensitivity | 100%, 25% to 300% |
| | Zapper Stick Invert | Off, Horizontal, Vertical, Both |
| | Zapper Motion | Off, Gyroscope, Accelerometer |
| | Zapper Motion Range | Whole screen, Fine (a quarter of the screen either way) |
| | Zapper Motion Sensitivity | 100% (about 20° for the whole range), 25% to 300% |
| | Zapper Motion Invert | Off, Horizontal, Vertical, Both |
| | Zapper Motion Sensor Rotation | 0°, 90°, 180°, 270° |
| VS. System | PPU | Auto (from an NES 2.0 header, or the RP2C03), RP2C03, the four RP2C04s, the five RC2C05s |
| | Swap Controllers | Auto (from an NES 2.0 header), Off, On |
| | DIP Switch 1 to 8 | Off, On |
| | DualSystem Screens | Both, Main board, Second board |
| | Second Board DIP Switch 1 to 8 (DualSystem) | Off, On |

The NTSC/PAL filter decodes the console's video signal as a TV of the time did: Composite with its
color fringes, blended dithering and dot crawl, or the cleaner S-Video. Its picture has two rows to a
line, so Scanlines can darken every other row; integer scaling or a smooth filter in the frontend
shows them evenly. Custom palettes go in the system folder as `nes.pal` or `custom.pal` (64 colors,
or 512 with the emphasis combinations).

Layer Selection and Channel Selection, at the end of Video and Audio, hide parts of the picture or
switch off sound channels, to see or hear one on its own: for ripping graphics or music, or a closer
look. With the background hidden the backdrop color shows and sprites drawn behind the background come
to the front; a hidden sprite shows what's under it. Only what's shown and heard changes: the game
still sees every layer (sprite 0 still hits) and every channel still runs, so it plays on the same,
and netplay, run-ahead and save states aren't affected.

## Building

    cmake -S . -B build
    cmake --build build --target arq_nes_libretro

This makes `arq_nes_libretro.so`; `libretro/arq_nes_libretro.info` goes in RetroArch's info directory.
The `arq_nes_arcade_libretro` target builds the same core for RetroArch's arcade folders: `arq_nes`
lets RetroArch unpack archives, so achievements recognize zipped games, while `arq_nes_arcade` takes
`.zip` and `.7z` files unopened, so MAME's VS. System and PlayChoice-10 sets load. Each release
carries both cores for x86-64 and 64-bit ARM Linux, with the AppImages and the APK.

For RetroArch on Android, build with the NDK. The cores are then named `arq_nes_libretro_android.so`
and `arq_nes_arcade_libretro_android.so`:

    cmake -S . -B build-android -DCMAKE_TOOLCHAIN_FILE=<NDK>/build/cmake/android.toolchain.cmake \
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-24
    cmake --build build-android --target arq_nes_libretro

The test tools are the `nesrun`, `coretest`, `selfdiff`, `lazytest`, `machinetest` and `oldstates`
targets (see Diagnostics).

## Standalone app

`arq_nes` runs games in a window without RetroArch. It is Arqulators' app (the `arqulators`
submodule), which arqGBA and arqN64 share; arqNES gives it its names and systems (`app.cmake`) and
its Disk System and achievement hooks (`app/`):

    git submodule update --init
    cmake -S . -B build -DARQ_NES_APP=ON
    cmake --build build --target arq_nes-app

`arqulators/package/appimage/build.sh`, then `package.sh` beside it, make AppImages for x86-64 and
64-bit ARM Linux in a Debian 11 container (Docker), with SDL2 built in.
`arqulators/package/android/build.sh` makes the Android APK.

### Running and controls

Run `arq_nes game.nes` (or a `.fds`, `.unf`, `.nsf`, `.zip` or `.7z` file), or drop a game on the
window. Esc, a controller's Hotkey + X or a right-click opens the menu, where all of these can be
changed.

| Keyboard | Does |
| --- | --- |
| Arrow keys | D-pad |
| X, Z | A, B |
| S, A | Turbo A, turbo B |
| Enter, Backspace | Start, Select |
| Q, W | L, R |
| 1, 2, 3, 4 | L2, R2, L3, R3 |
| Tab (held) | Fast-forward |
| R | Rewind |
| P | Pause |
| F2 | Restart |
| F5, F7 | Save, load a state |
| F6, F8 | Change the state slot |
| F3 | Show the frame rate |
| F9 | Start or stop recording |
| F11 | Full screen |
| F12 | Screenshot |

Controllers work too, one per player, with ROCKNIX's hotkeys held with the Hotkey (Home, or Select
on a controller without one): Start twice quits (the second held a second), A pauses, R and L save
and load a state, R2 turns fast-forward on or off, L2 rewinds, X opens the menu, Y shows the frame
rate and B takes a screenshot. A touch screen aims and fires the Zapper.

### Menu

The menu has four tabs, which L and R move between: General (recent games, Load Game, the app's
settings and Quit), Game (state slots with pictures, cheats, Disk Sides for disk games, Restart,
screenshots, recording and Close Game), Core (the core's options, as above) and Extras (netplay and
RetroAchievements). In the game list, L and R page through it, faster the longer they're held, and
L2 and R2 jump by letter.

### Netplay

The app's netplay connects arq_nes to arq_nes. Every device runs the game, kept in step, with each
controller on a device a player, up to four. The host's game loads from the other devices' folders
by its file name. Achievements need the system's libcurl, and recording needs its ffmpeg.

### Files

The app's settings are in `~/.config/arq_nes/frontend.cfg`, the core's options in
`~/.config/arq_nes/arq_nes.cfg` and the recent games in `~/.config/arq_nes/recent.txt`. `disksys.rom`
goes in `~/.config/arq_nes/system`, and saves, states, screenshots and cheats in
`~/.local/share/arq_nes`. On ROCKNIX, the app follows ROCKNIX's other standalone emulators: BIOS
files come from `roms/bios`, saves sit beside the games, and states and screenshots go in
`roms/savestates` and `roms/screenshots`. Saves and Folders in the app's settings changes each of
these.

## Accuracy

What games show and play comes first; test ROMs that probe corners no game reaches come second.

- The PPU draws each pixel at the cycle it would on the console, so mid-frame effects, split screens
  and sprite 0 hits land where they should.
  - **Exact** models the PPU half a dot at a time, after TriCNES. It passes all 147 of
    AccuracyCoin's tests, and it's the reference the other two are checked against. It is many times
    slower: for desktops.
  - **Balanced** finds and fetches sprites dot by dot as the hardware does, with the console's
    address latch, read buffer and OAM corruption quirks. It passes all 147 too, at under twice
    Fast's cost.
  - **Fast**, the default, draws whole tiles and lines where nothing can change them, and passes
    132.
- The APU passes blargg's `apu_test` suite, including its DMC tests, and mixes its channels as the
  console's nonlinear mixer does. The Disk System's, VRC6's, VRC7's, MMC5's, Namco 163's and Sunsoft
  5B's sound chips are emulated as NESdev documents them: the VRC7 with its own instruments (the
  chip's dump) and six channels, the Namco 163 as loud as each board's submapper says (11-19.5 dB over
  the 2A03), the MMC5's PCM with its read mode and IRQ, the FDS's modulation by NESdev's formula.
- Save states are deterministic, so netplay, rewind and run-ahead stay in step. They leave out the
  sound mixer's settings and output, so players can set volumes, positions and channels as they
  like and still match, and a state saved on x86-64 loads on ARM and the other way round. A state
  is checked whole before any of it is taken: one for another cartridge, or one the console can't
  be in, is refused and the game goes on as it was. States from arqNES 1.0 to 1.8 load too, except in a
  32-bit x86 build; netplay needs the same version on both sides. RetroAchievements, cheats (Game
  Genie and raw codes) and memory maps are supported.

## Testing

- **AccuracyCoin:** 147 of 147 with Exact and Balanced, 132 with Fast.
- **blargg's tests:** `apu_test` passes, with its DMC tests, and so do `apu_reset` and his MMC3
  tests (those for the older chip with a header that names it, NES 2.0 submapper 4). Two of his PPU
  tests depend on how the console starts, and fail from arqNES's power-on:
  - `sprite_overflow_tests/5.Emulator`, in Balanced and Exact. It turns rendering off partway through a
    line, which corrupts a row of OAM that depends on the dot. From about four in five starting dots
    it passes. Fast doesn't model the corruption.
  - `ppu_vbl_nmi/10-even_odd_timing`, in Exact. It passes at one of the four CPU/PPU alignments a
    console can start at; blargg notes that his tests fail at some.
- **Speed changes:** every change made for speed is run across my games before and after, with a
  fixed button script, and has to leave the picture, the sound and the console's RAM unchanged in
  Fast and Balanced. Fast-forward's skipped frames have to leave the frame shown unchanged too.
- **Accuracy changes:** a change that alters Balanced's picture is compared with Exact's in every
  game whose picture changed, at several points; most have to come closer to it, and those that
  don't are looked into one by one.
- **Save states:** `coretest` checks that a state taken and loaded again replays the same picture
  and sound. Every game is also run with run-ahead (each frame run unseen, the state loaded back, the
  frame run again) and has to match a run without it; one game per mapper has to play the same on
  x86-64, 64-bit ARM and 32-bit ARM, from boot and from a state another of them saved. States of 1.0 to
  1.8 are saved at many points of the test ROMs (a sample playing, a DMA waiting, a pad half read), and
  the game has to go on from them as it did there, but for what the APU and DMA time otherwise now.

## Performance

Frames per second on a Raspberry Pi 5 (Cortex-A76, 2.4 GHz), one core, unthrottled, every frame
drawn, through the libretro API with the same harness for every core. Full speed is about 60. The
games are four commercial ones: a scrolling platformer on the plain NROM board, two MMC3 games with
raster splits and many sprites, and an MMC1 action game. AccuracyCoin scores are each core's own.

| Core | NROM platformer | MMC3 game 1 | MMC3 game 2 | MMC1 game | AccuracyCoin |
| --- | --- | --- | --- | --- | --- |
| arqNES, Fast | 4317 | 3020 | 2989 | 3644 | 132 |
| arqNES, Balanced | 2514 | 2059 | 1777 | 2459 | 147 |
| arqNES, Exact | 155 | 150 | 149 | 157 | 147 |
| Nestopia (built from its source, October 2026) | 1308 | 949 | 934 | 1198 | 147 |
| Nestopia 1.53, as Batocera ships it | 1536 | 1134 | 1104 | 1500 | doesn't finish |
| FCEUmm, as Batocera ships it | 2450 | 2375 | 2303 | 2363 | 84 |
| Mesen 0.9.9, as Batocera ships it | 394 | 376 | 365 | 351 | 109 |

Balanced runs about twice as fast as the current Nestopia at the same score, and Fast over three times
as fast. Fast is also 1.3 to 1.8 times as fast as FCEUmm. The NTSC/PAL filter decodes only
the lines that changed: 0.1 to 0.4 ms a frame there in these games, and about 2 ms in the worst case, a
PAL picture that changes everywhere.

## How it works

**Three PPUs.** Exact (`src/ppu.c`) steps the PPU every master clock with half-dot
latches. Fast and Balanced (`src/ppu-fast.c`) are caught up lazily: the PPU runs only when the CPU
touches it, or when something it does could reach the CPU (an NMI, a sprite 0 hit it's polling for,
a board's IRQ).

**Whole tiles at once.** Where nothing can intervene, Fast and Balanced draw eight pixels of a tile
in one step: the background from its shift registers, and the sprite slots' pixels composited at
once with NEON or SSE. Balanced still finds and fetches sprites as the hardware does, but runs a
tile's eight dots of that work together, and a stretch of sprite evaluation in one pass, skipping
the sprites not on the line.

**Quiet cycles.** The CPU knows how many cycles can pass before the PPU, the APU or the board could
change anything it sees, and runs that many with only its memory accesses, counting their time when
the budget runs out. A loop that does nothing but wait on `$2002` skips its passes to the moment the
flag can change. An MMC3's IRQ counter is bounded by where its A12 line can next rise.

**Sound.** The APU advances its channels in bulk to the next point where a channel's output can
change, and each sample is the average level since the last one.

**Frames nobody sees.** On fast-forward and run-ahead, frames the frontend won't show skip their
pixels unless a Zapper or a sprite 0 hit needs them.

## Diagnostics

The test tools run a game headless. `nesrun <rom> [frames]` prints a test ROM's result, or a hash of
the last frame; `coretest <core> <rom>` drives any libretro core and checks its save states;
`selfdiff <rom> [frames]` runs Exact and Fast side by side and reports the first frame they differ
(`SELFDIFF_PPU=F`, `B` or `E` puts that PPU on both, to test the CPU's and APU's shortcuts alone);
`lazytest [rounds] [seed]` checks the APU's shortcuts against single cycles on random writes;
`machinetest [rom] [rounds] [seed]` checks DMA lengths, resets and states with bad bytes in them;
`oldstates <rom> <state> [rounds] [seed]` loads a state of 1.0 to 1.8, whole and damaged.
`nesrun` takes these environment variables:

| Variable | Effect |
| --- | --- |
| `NESRUN_BALANCED=1`, `NESRUN_EXACT=1` | The Balanced or Exact PPU |
| `NESRUN_PRESS="frame:mask[:frames],..."` | Hold controller 1's buttons (bit 0 A to bit 7 Right) |
| `NESRUN_KEYS="frame:key[:frames],..."` | Hold Famicom keyboard keys, by libretro key code |
| `NESRUN_RESET=frame` | Press reset then |
| `NESRUN_DISK="frame:side,..."` | Put a disk side in the drive from then, -1 for none |
| `NESRUN_BIOS=<file>` | The Disk System BIOS |
| `NESRUN_CHEAT=<codes>`, `NESRUN_JUMPER=n` | Cheats, and the cart's jumper setting |
| `NESRUN_RAM=n` | Console RAM at power-on: 0 all $FF, 1 runs of $00 and $FF, 2 all $00 |
| `NESRUN_FAMICOM=1` | The Famicom's output filter |
| `NESRUN_OVERCLOCK=lines`, `NESRUN_POSTRENDER=1`, `NESRUN_SPRITES=1` | Overclock, after the picture; no sprite limit |
| `NESRUN_SKIP=1` | Every frame but the last runs as one nobody sees |
| `NESRUN_WAV=<file>`, `NESRUN_PPM=<file>`, `NESRUN_RAM=<file>` | Write the sound, the last frame, or the console's RAM |
| `NESRUN_TEXT=1`, `NESRUN_INFO=1` | Print the name table as text; print the header as read and stop |

`coretest`'s own variables are listed at the top of `tests/coretest.c`.

## Known gaps

- The fast PPU misses 15 of AccuracyCoin's 147 tests, on behavior no game is known to depend on.
- The frame counter's IRQ stays off from power-on until a game first writes `$4017`, where the console
  starts with it on: some clones' carts hang with it. `$4015` shows its flag as the console does.
- Overclock gives games extra CPU time each frame; a few games misbehave with it.
- The app's netplay connects only to another arq_nes, not to RetroArch.

## Credits

Code taken from other projects, each under its own license (see License):

- **TriCNES** (Chris Siebert, MIT): the PPU model, in `src/ppu.c` and `struct Ppu` in `src/nes.h`;
  Balanced's sprites in `src/ppu-fast.c`, adapted from it; and how the MMC3's counter sees A12, in
  `src/boards/mmc3.c`. Up to 1.8 the timing of the frame counter, DMC, `$4015`, DMA and controllers
  followed it too.
- **FCEUmm** (Xodnizel, CaH4e3, NewRisingSun, the libretro team and others, GPL-2.0-or-later): the
  cartridge boards in `src/fceu/boards/` and the mapping functions they use, and the palettes in
  `libretro/palettes.inc`.
- **emu2413** (Mitsutaka Okazaki, MIT) and **ares** (ares team, ISC): what the VRC7's and the karaoke
  board's FM synthesizer is made from, in Arqulators' `snd/opll`.
- **MAME** (BSD-3-Clause): the VS. System and PlayChoice-10 sets' chip layouts, boards, PPUs and
  controllers, and the other NES-based arcade sets' chip layouts, read from its drivers by
  `tools/arcadesets.py` into `src/arcade-sets.inc`, how those cabinets' boards behave, and the
  VT02, VT03, VT09 and VT369 sets and their controls, by `tools/vtsets.py` into `src/vt-sets.inc`.
- **RetroArch** (MIT, public domain): libretro-common, the LZMA SDK and rcheevos, in Arqulators'
  `deps/`.
- **stb_truetype** (Sean Barrett, public domain or MIT): the app's text, in Arqulators' `app/`.
- **Inter** (The Inter Project Authors) and **Chakra Petch** (The Chakra Petch Project Authors),
  OFL-1.1: the app's and the NSF player's fonts.

Read for how the hardware behaves, without code taken: **Mesen** (the VS. System boards and their
protection, DualSystem wiring, and several unlicensed boards), the **NESdev Wiki**, and **Nestopia**.
Where arqNES's code had followed Mesen's too closely (mappers 108 submapper 4, 301 and 538, and the
DualSystem's frame), it was written again from behaviour notes, kept in `docs/notes/`, without the
old code at hand.

The APU's frame counter, DMC, registers and controller ports, both DMAs and the CPU's cycle were
written again after 1.8, to no longer follow TriCNES. Notes were first taken from hardware sources
(`docs/notes/`); separately, the old code was read and only what the rest of arqNES expects of it was
described; the new code was written from these two, without the old code at hand. A last pass compared
new and old and found nothing carried over but what the hardware or arqNES itself dictates. The new code hasn't
been compared with TriCNES's own.

Test ROMs: AccuracyCoin, blargg's NES tests and the nes-test-roms collection.

## AI assistance

arqNES was written with heavy use of an AI coding assistant, Anthropic's Claude (through Claude
Code). Most of the code, comments and documentation were drafted by it at Magnominus's direction. He
chose what to build and decides what goes in. Each change was tested on his PCs and handhelds first,
and the accuracy and speed claims here come from those tests, listed above, not from the
assistant's word.

## License

Distributed under the GNU General Public License, version 2 or (at your option) any later version
(`LICENSE`), as arqNES's own files and FCEUmm's boards are. Each part keeps its own notice:

| Part | License |
| --- | --- |
| `src/`, `libretro/`, `tests/`, `tools/`, `app/`, `app.cmake` | GPL-2.0-or-later; `src/ppu.c`, `struct Ppu` in `src/nes.h`, Balanced's sprites in `src/ppu-fast.c` and the A12 filter in `src/boards/mmc3.c` follow TriCNES (MIT, `LICENSES/MIT.txt`) |
| `src/fceu/` | GPL-2.0-or-later, from FCEUmm |
| `arqulators/` | its own notices: GPL-2.0-or-later, `snd/opll` with emu2413's MIT (`LICENSES/MIT-emu2413.txt`) and ares's ISC notices, `libretro/libretro.h` MIT, with the fonts under the SIL Open Font License 1.1 and its `deps/` MIT and public domain |
