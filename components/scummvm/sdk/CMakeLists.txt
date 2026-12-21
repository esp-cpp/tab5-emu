# ScummVM (its startrek engine: Star Trek: 25th Anniversary; mohawk's Myst;
# scumm's v7 games: Rebel Assault I and II) as
# an emulator-SDK core: one file, scummvm.core, which runs on any firmware with
# the SDK (esp-cpp/emu-sdk 1.8: USB keyboard and mouse). The backend
# (scummvm/backends/platform/esp32) builds on emu-sdk's compat layer, with its
# SDK paths (the engine's and the mixer's tasks, its teardown at unload); its
# allocations go to its PSRAM arena (psram_alloc.syms, as the firmware build).
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/scummvm.core
cmake_minimum_required(VERSION 3.20)
project(scummvm-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(SVM "${CMAKE_CURRENT_LIST_DIR}/../scummvm")
include(${SVM}/backends/platform/esp32/sources.cmake)
list(TRANSFORM SCUMMVM_SOURCES PREPEND "${SVM}/")
execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)

emu_sdk_add_core(scummvm
  VERSION "${version}"
  COMPAT
  SOURCES ${SCUMMVM_SOURCES} "${CMAKE_CURRENT_LIST_DIR}/scummvm_core.cpp"
  INCLUDE_DIRS "${SVM}/backends/platform/esp32/include" "${SVM}/backends/platform/esp32/generated" "${SVM}"
               "${SVM}/engines"
  # (the defines of the firmware builds of esp-cpp's emulators)
  DEFINITIONS HAVE_CONFIG_H POSIX RELEASE_BUILD NONSTANDARD_SAVE_PATH ENABLE_STARTREK=STATIC_PLUGIN
              ENABLE_MOHAWK=STATIC_PLUGIN ENABLE_MYST ENABLE_SCUMM=STATIC_PLUGIN ENABLE_SCUMM_7_8
              "DATA_PATH=\"/sdcard/scummvm\"" "SCUMMVM_CORE_VERSION=\"${version}\""
  # (RTTI: mohawk's Myst checks the type of the hotspot that runs a script
  # with dynamic_cast)
  OPTIONS -Os -fno-exceptions -frtti -w
  REDEFINE_SYMS "${SVM}/backends/platform/esp32/psram_alloc.syms")
