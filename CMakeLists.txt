cmake_minimum_required(VERSION 3.13)
project(arqNES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

find_package(ZLIB REQUIRED)

set(CORE_SOURCES
	src/apu.c
	src/boards/asic.c
	src/boards/bandai.c
	src/boards/basic.c
	src/boards/discrete.c
	src/boards/fds.c
	src/boards/jy.c
	src/boards/list.c
	src/boards/mmc3.c
	src/boards/mmc5.c
	src/boards/multicart.c
	src/boards/nsf.c
	src/boards/rare.c
	src/boards/sachen.c
	src/sound/emu2413.c
	src/bus.c
	src/cart.c
	src/cheat.c
	src/cpu.c
	src/supervision/supervision.c
	src/gamate/gamate.c
	src/supervision/w65c02.c
	src/input.c
	src/nes.c
	src/par.c
	src/genie.c
	src/ppu.c
	src/ppu-fast.c
	src/state.c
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

# FCEUmm's board files, for the mappers without a board of arqNES's own
file(GLOB FCEU_BOARDS src/fceu/boards/*.c)
set_source_files_properties(${FCEU_BOARDS} PROPERTIES COMPILE_OPTIONS "-w")
add_library(arq_nes STATIC ${CORE_SOURCES} src/fceu/bridge.c ${FCEU_BOARDS})
target_include_directories(arq_nes PUBLIC src src/boards)
target_include_directories(arq_nes PRIVATE src/fceu src/fceu/boards shared/libretro)
target_link_libraries(arq_nes PUBLIC ZLIB::ZLIB m)
target_compile_options(arq_nes PRIVATE -O3 -falign-functions=64)
set_source_files_properties(src/sound/emu2413.c PROPERTIES COMPILE_OPTIONS "-w")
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

# The libretro core, with the Arqulators pieces it uses (libretro.h, core options) copied into shared/
# (tools/check-shared.sh compares them with the submodule)
add_library(arq_nes-shared STATIC shared/libretro/options.c)
target_include_directories(arq_nes-shared PUBLIC shared/libretro)
set_target_properties(arq_nes-shared PROPERTIES POSITION_INDEPENDENT_CODE ON)
# RetroArch's archive reading (libretro/deps), for games in a .zip or .7z, as arqGBA has it
file(GLOB_RECURSE ARCHIVE_SOURCES libretro/deps/libretro-common/*.c libretro/deps/7zip/*.c)
add_library(retro-archive STATIC ${ARCHIVE_SOURCES})
target_include_directories(retro-archive PUBLIC libretro/deps/libretro-common/include PRIVATE libretro/deps)
target_compile_definitions(retro-archive PRIVATE HAVE_ZLIB HAVE_7ZIP)
target_compile_options(retro-archive PRIVATE -w -O2)
set_target_properties(retro-archive PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(arq_nes_libretro SHARED libretro/libretro.c libretro/composite.c)
if(ANDROID)
	set_target_properties(arq_nes_libretro PROPERTIES OUTPUT_NAME arq_nes_libretro_android)
endif()
target_link_libraries(arq_nes_libretro arq_nes arq_nes-shared retro-archive ZLIB::ZLIB m)
set_target_properties(arq_nes_libretro PROPERTIES PREFIX "")
target_link_options(arq_nes_libretro PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/shared/libretro/link.T -Wl,--no-undefined)

# arq_nes_arcade, the same core for RetroArch's arcade folders: it takes .zip and .7z unopened, so MAME's
# VS. System and PlayChoice-10 sets load (arq_nes leaves archives to RetroArch, for achievements)
add_library(arq_nes_arcade_libretro SHARED libretro/libretro.c libretro/composite.c)
target_compile_definitions(arq_nes_arcade_libretro PRIVATE ARQ_NES_ARCADE)
if(ANDROID)
	set_target_properties(arq_nes_arcade_libretro PROPERTIES OUTPUT_NAME arq_nes_arcade_libretro_android)
endif()
target_link_libraries(arq_nes_arcade_libretro arq_nes arq_nes-shared retro-archive ZLIB::ZLIB m)
set_target_properties(arq_nes_arcade_libretro PROPERTIES PREFIX "")
target_link_options(arq_nes_arcade_libretro PRIVATE -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/shared/libretro/link.T -Wl,--no-undefined)

# arq_nes, the standalone app: Arqulators' (arqulators/app, the only part that needs the submodule) with
# the core linked in, named by app.cmake
option(ARQ_NES_APP "Build arq_nes, the standalone SDL2 app" OFF)
if(ARQ_NES_APP)
	add_subdirectory(arqulators)
	arqulators_app(arq_nes-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c libretro/composite.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS arq_nes arqulators-libretro)
endif()

# Drives the libretro core like a frontend and checks save states replay exactly
add_executable(coretest tests/coretest.c)
target_include_directories(coretest PRIVATE shared/libretro)
target_link_libraries(coretest ZLIB::ZLIB dl)
