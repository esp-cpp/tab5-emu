# GBA (gpSP) as an emulator-SDK core: one file, gba.core, which runs on any
# firmware with the SDK (esp-cpp/emu-sdk 1.6: on the ESP32-P4 with the RISC-V
# recompiler, its code in the SDK's code memory; elsewhere the interpreter).
# The glue (../src/gba.cpp, a libretro host written for the firmware's
# BoxEmu) builds on emu-sdk's compat layer (COMPAT), with its SDK paths.
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/gba.core
cmake_minimum_required(VERSION 3.20)
project(gba-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(P "${CMAKE_CURRENT_LIST_DIR}/..")
set(GPSP "${P}/gpsp")
set(COMMON "${GPSP}/libretro/libretro-common")
set(sources
  ${GPSP}/main.c ${GPSP}/gba_memory.c ${GPSP}/savestate.c ${GPSP}/input.c ${GPSP}/sound.c
  ${GPSP}/cheats.c ${GPSP}/memmap.c ${GPSP}/serial.c ${GPSP}/gbp.c ${GPSP}/rfu.c
  ${GPSP}/serial_proto.c ${GPSP}/libretro/libretro.c ${GPSP}/gba_cc_lut.c
  ${GPSP}/video.cc ${GPSP}/cpu.cc ${GPSP}/open_gba_bios.c
  ${COMMON}/compat/compat_posix_string.c ${COMMON}/compat/compat_strl.c
  ${COMMON}/compat/fopen_utf8.c ${COMMON}/encodings/encoding_utf.c
  ${COMMON}/file/file_path.c ${COMMON}/file/file_path_io.c
  ${COMMON}/streams/file_stream.c ${COMMON}/string/stdstring.c
  ${COMMON}/time/rtime.c ${COMMON}/vfs/vfs_implementation.c
  ${P}/src/gba.cpp ${CMAKE_CURRENT_LIST_DIR}/gba_core.cpp)
set(defs __LIBRETRO__ ROM_BUFFER_SIZE=16)
# the RISC-V recompiler (gpsp/riscv) on the ESP32-P4, as the firmware builds it
if(EMU_SDK_TARGET STREQUAL "esp32p4")
  list(APPEND sources ${GPSP}/cpu_threaded.c ${GPSP}/riscv/riscv_stub.S)
  list(APPEND defs RISCV_ARCH HAVE_DYNAREC MMAP_JIT_CACHE ROM_TRANSLATION_CACHE_SIZE=2097152
       RAM_TRANSLATION_CACHE_SIZE=393216 ROM_BRANCH_HASH_BITS=14 CONFIG_TAB5_EMU_GBA_DYNAREC=1)
endif()
execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)

emu_sdk_add_core(gba
  VERSION "${version}"
  COMPAT
  SOURCES ${sources}
  INCLUDE_DIRS "${P}/include" "${GPSP}" "${GPSP}/libretro" "${COMMON}/include" "${P}/src"
  DEFINITIONS ${defs} "GBA_CORE_VERSION=\"${version}\""
  OPTIONS -O3 -fno-strict-aliasing -fjump-tables -ftree-switch-conversion
          "SHELL:-include ${GPSP}/retro_inline.h" -w
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=incompatible-pointer-types>
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=int-conversion>
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=implicit-function-declaration>
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=discarded-qualifiers>)
