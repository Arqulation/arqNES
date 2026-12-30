cmake_minimum_required(VERSION 3.13)
project(arqNES C)

# A Mac builds for the other kind of Mac too: the processor asked for, not this one's (one at a time)
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
	set(CMAKE_SYSTEM_PROCESSOR ${CMAKE_OSX_ARCHITECTURES})
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

set(CORE_SOURCES
	src/apu.c
	src/boards/asic.c
	src/boards/bandai.c
	src/boards/basic.c
	src/boards/cabinet.c
	src/boards/discrete.c
	src/boards/fds.c
	src/boards/homebrew.c
	src/boards/jy.c
	src/boards/onebus.c
	src/boards/rainbow.c
	src/boards/vtsound.c
	src/boards/list.c
	src/boards/mmc3.c
	src/boards/mmc5.c
	src/boards/multicart.c
	src/boards/nsf.c
	src/boards/rare.c
	src/boards/sachen.c
	src/boards/vsbootleg.c
	src/bus.c
	src/cart.c
	src/cheat.c
	src/cpu.c
	src/input.c
	src/nes.c
	src/par.c
	src/genie.c
	src/ppu.c
	src/ppu-fast.c
	src/state.c
	src/state-v1.c
	src/arcade.c
)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
	include(CheckCSourceCompiles)
	check_c_source_compiles("#if !defined(__ARM_ARCH) || __ARM_ARCH < 7 || __ARM_ARCH_PROFILE == 'M'
#error not ARMv7-A or later
#endif
int main(void) { return 0; }" ARQ_NES_THUMB2)
	# Thumb-2's smaller machine code footprint improves i-cache locality while cutting binary size by approx. 20% - games run about ~0.8-2.5% faster
	if(ARQ_NES_THUMB2)
		add_compile_options(-mthumb)
		add_link_options(-mthumb)
	endif()
endif()

# Arqulators, from the arqulators submodule (git submodule update --init): libretro.h and the libretro core's
# options, RetroArch's archive reading, and the app.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/CMakeLists.txt)
	message(FATAL_ERROR "arqNES builds with the arqulators submodule: git submodule update --init")
endif()
add_subdirectory(arqulators)

# FCEUmm's board files, for the mappers without a board of arqNES's own
file(GLOB FCEU_BOARDS src/fceu/boards/*.c)
set_source_files_properties(${FCEU_BOARDS} PROPERTIES COMPILE_OPTIONS "-w")
add_library(arq_nes STATIC ${CORE_SOURCES} src/fceu/bridge.c ${FCEU_BOARDS})
target_include_directories(arq_nes PUBLIC src src/boards)
target_include_directories(arq_nes PRIVATE src/fceu src/fceu/boards arqulators/libretro)
target_link_libraries(arq_nes PUBLIC ZLIB::ZLIB m)
# The VRC7's and the karaoke board's FM synthesizer (snd/opll), and a VS. bootleg's Z80 and SN76489s
target_link_libraries(arq_nes PRIVATE arqulators-opll arqulators-z80 arqulators-sn76489)
target_compile_options(arq_nes PRIVATE -O3 -falign-functions=64)
# The core's parts call each other every master clock: let the compiler inline across its files
include(CheckIPOSupported)
check_ipo_supported(RESULT ipo)
if(ipo)
	set_property(TARGET arq_nes PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

# Headless runner for test ROMs and library sweeps
add_executable(nesrun tests/nesrun.c)
target_link_libraries(nesrun arq_nes m)

# Checks the PPU's catch-up and fast paths against clocking it every master clock
add_executable(selfdiff tests/selfdiff.c)
target_link_libraries(selfdiff arq_nes)

# Checks the APU's bulk runs and quiet counts against single cycles
add_executable(lazytest tests/lazytest.c)
target_link_libraries(lazytest arq_nes)

# Checks DMA lengths, resets and the $4017 rule on small programs, and save states with bad bytes in them
add_executable(machinetest tests/machinetest.c)
target_link_libraries(machinetest arq_nes)

# Checks that a save state from arqNES 1.0 to 1.8 loads, and that a damaged one does no harm
add_executable(oldstates tests/oldstates.c)
target_link_libraries(oldstates arq_nes)

# The libretro core, with Arqulators' libretro pieces (core options) and RetroArch's archive reading for
# games in a .zip or .7z (arqulators-archive)

add_library(arq_nes_libretro SHARED libretro/libretro.c libretro/composite.c libretro/keypages.c)
if(ANDROID)
	set_target_properties(arq_nes_libretro PROPERTIES OUTPUT_NAME arq_nes_libretro_android)
endif()
target_link_libraries(arq_nes_libretro arq_nes arqulators-libretro arqulators-archive ZLIB::ZLIB m)
set_target_properties(arq_nes_libretro PROPERTIES PREFIX "")
if(APPLE)
	# Apple's linker has no version script; it exports by name and refuses undefined names by itself
	target_link_options(arq_nes_libretro PRIVATE -Wl,-exported_symbol,_retro_*)
else()
	target_link_options(arq_nes_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)
endif()

# arq_nes_arcade, the same core for RetroArch's arcade folders: it takes .zip and .7z unopened, so MAME's
# VS. System and PlayChoice-10 sets load (arq_nes leaves archives to RetroArch, for achievements)
add_library(arq_nes_arcade_libretro SHARED libretro/libretro.c libretro/composite.c libretro/keypages.c)
target_compile_definitions(arq_nes_arcade_libretro PRIVATE ARQ_NES_ARCADE)
if(ANDROID)
	set_target_properties(arq_nes_arcade_libretro PROPERTIES OUTPUT_NAME arq_nes_arcade_libretro_android)
endif()
target_link_libraries(arq_nes_arcade_libretro arq_nes arqulators-libretro arqulators-archive ZLIB::ZLIB m)
set_target_properties(arq_nes_arcade_libretro PROPERTIES PREFIX "")
if(APPLE)
	# Apple's linker has no version script; it exports by name and refuses undefined names by itself
	target_link_options(arq_nes_arcade_libretro PRIVATE -Wl,-exported_symbol,_retro_*)
else()
	target_link_options(arq_nes_arcade_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)
endif()

# arq_nes, the standalone app: Arqulators' (arqulators/app) with the core linked in, named by app.cmake
option(ARQ_NES_APP "Build arq_nes, the standalone SDL2 app" OFF)
if(ARQ_NES_APP)
	arqulators_app(arq_nes-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c libretro/composite.c libretro/keypages.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS arq_nes arqulators-libretro)
endif()

# Drives the libretro core like a frontend and checks save states replay exactly
add_executable(coretest tests/coretest.c)
target_include_directories(coretest PRIVATE arqulators/libretro)
target_link_libraries(coretest ZLIB::ZLIB dl)
