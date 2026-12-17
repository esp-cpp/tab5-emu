# SNES (snes9x2005) as an emulator-SDK core: one file, snes.core, which runs on
# any firmware with the SDK (esp-cpp/emu-sdk 1.6: the SuperFX recompiler's
# code in the SDK's code memory, the ROM in a 6 MB scratch block). The glue
# (../src: the APU on core 1, the drawing on both cores) builds on emu-sdk's
# compat layer (COMPAT), with its SDK paths.
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/snes.core
cmake_minimum_required(VERSION 3.20)
project(snes-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(P "${CMAKE_CURRENT_LIST_DIR}/..")
set(CORE "${P}/snes9x2005/source")
file(GLOB core_sources "${CORE}/*.c")
list(FILTER core_sources EXCLUDE REGEX "(dsp1emu|dsp2emu|dsp4emu|apu|soundux|spc700)\\.c$")
set(glue_sources ${P}/src/snes_glue.c ${P}/src/snes.cpp ${P}/src/snes_r1_rec.c ${P}/src/r1_play.c
                 ${P}/src/r1_gfx.c ${P}/src/r1_tile.c ${P}/src/r1_clip.c)
# the drawing's hot paths at -O3, as the firmware builds them
set_source_files_properties(${CORE}/tile.c ${CORE}/gfx.c ${P}/src/r1_tile.c ${P}/src/r1_gfx.c
                            PROPERTIES COMPILE_OPTIONS "-O3")
execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)

emu_sdk_add_core(snes
  VERSION "${version}"
  COMPAT
  SOURCES ${core_sources} ${glue_sources} "${CMAKE_CURRENT_LIST_DIR}/snes_core.cpp"
  INCLUDE_DIRS "${P}/include" "${CORE}" "${P}/snes9x2005/libretro-common/include" "${P}/src"
  # (the APU on core 1, as the firmware's default build has it)
  DEFINITIONS USE_BLARGG_APU LOAD_FROM_MEMORY LAGFIX __LIBRETRO__ SNES_HOST_ROM_ALLOC
              CONFIG_TAB5_EMU_SNES_APU_CORE1=1 "SNES_CORE_VERSION=\"${version}\""
  OPTIONS -O2 -fno-strict-aliasing -fjump-tables -ftree-switch-conversion -w
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=incompatible-pointer-types>
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=int-conversion>
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=implicit-function-declaration>
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=discarded-qualifiers>)
