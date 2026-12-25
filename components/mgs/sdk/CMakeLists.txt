# Metal Gear Solid (the decompilation on psyz) as an emulator-SDK core: one
# file, mgs.core, which runs on any firmware with the SDK (esp-cpp/emu-sdk
# 1.9: FreeRTOS's task calls, spinlocks and timers for the port, the board's
# 2D fills, the memory card in the firmware's saves folder). The game and its
# port build as in the firmware (../CMakeLists.txt), the glue (../src) on
# emu-sdk's compat layer, its Tab5 calls through include/tab5-emu.hpp.
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> -DEMU_SDK_ESPP_DIR=<espp> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/mgs.core
cmake_minimum_required(VERSION 3.20)
project(mgs-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(M "${CMAKE_CURRENT_LIST_DIR}/..")
set(MGS_ROOT ${M}/mgs_reversing)
set(PSYZ ${M}/psyz/psyz)
set(PSYQ ${M}/psyz/decomp)
# (the firmware build's lists: ../CMakeLists.txt)
file(GLOB_RECURSE SRC_GAME ${MGS_ROOT}/source/*.c)
list(FILTER SRC_GAME EXCLUDE REGEX "/overlays/")
list(FILTER SRC_GAME EXCLUDE REGEX "/contrib/")
list(FILTER SRC_GAME EXCLUDE REGEX "/stagevr/")
list(FILTER SRC_GAME EXCLUDE REGEX "/snake_vr/")
list(FILTER SRC_GAME EXCLUDE REGEX "/stage/")
list(APPEND SRC_GAME ${MGS_ROOT}/source/stage/_stage.c ${MGS_ROOT}/port/stage_union.c)
set(SRC_OVERLAYS)
foreach(ovl s07a s11e s11i d18ar s08br s19br)
  file(GLOB OVL_SRC ${MGS_ROOT}/source/overlays/${ovl}/*.c)
  list(APPEND SRC_OVERLAYS ${OVL_SRC})
endforeach()
file(GLOB SRC_PSYZ ${PSYZ}/src/psyz/*.c)
list(FILTER SRC_PSYZ EXCLUDE REGEX "libgte_hw_sqrt")
list(FILTER SRC_PSYZ EXCLUDE REGEX "libsn")
include(${M}/psyq_sources.cmake)
set(SRC_PSYQ ${GAME_SOURCE_FILES_PSYQ})
foreach(extra libspu/s_ini.c libspu/s_crwa.c libspu/s_gva.c libspu/s_i.c libspu/s_ih.c libspu/s_snv.c libpress/dec.c)
  if(EXISTS ${PSYQ}/src/${extra})
    list(APPEND SRC_PSYQ ${PSYQ}/src/${extra})
  endif()
endforeach()
list(REMOVE_DUPLICATES SRC_PSYQ)
# (port/stage_stubs.c stands in for these: the firmware's archive link never
# pulls them in, a core's object link would see both)
list(FILTER SRC_PSYQ EXCLUDE REGEX "/libsnd/(ssinit|vm_init|vm_f)\\.c$")
set(SRC_PORT
  ${MGS_ROOT}/port/psyz_port.c ${MGS_ROOT}/port/psyq_compat.c ${MGS_ROOT}/port/soft_render.c
  ${MGS_ROOT}/port/platform_headless.c ${MGS_ROOT}/port/stage_stubs.c ${MGS_ROOT}/port/spu_compat.c
  ${MGS_ROOT}/port/esp32_threads.c ${MGS_ROOT}/port/esp32_context.c ${MGS_ROOT}/port/esp32_vblank.c ${MGS_ROOT}/port/esp32_text.c
  ${MGS_ROOT}/port/esp32_arena.c ${MGS_ROOT}/port/virtual_cd.c)
set(MGS_C_SRCS ${SRC_GAME} ${SRC_OVERLAYS} ${SRC_PORT} ${SRC_PSYZ} ${SRC_PSYQ})

set_source_files_properties(${MGS_C_SRCS} PROPERTIES
  COMPILE_OPTIONS
    "-std=gnu17;-w;-fno-strict-aliasing;-fjump-tables;-ftree-switch-conversion;-Wno-error;-Wno-incompatible-pointer-types;-Wno-int-conversion;-Wno-implicit-function-declaration;-Wno-builtin-declaration-mismatch;-Wno-return-mismatch;-include;string.h;-include;gtemac.h;-include;${MGS_ROOT}/port/mgs_printf.h"
  COMPILE_DEFINITIONS
    "INTEGRAL;__psyz;VERSION_PC;NON_MATCHING;PERMUTER;HARD_LINK;_internal_version_us;MGS_START_STAGE=\"title\";MGS_THREAD_STACK_CAPS=MALLOC_CAP_SPIRAM;MGS_PORT_TASK_STACK_CAPS=MALLOC_CAP_SPIRAM;MGS_CODEC_SCREEN=1")
set_property(SOURCE ${SRC_PSYQ} APPEND PROPERTY COMPILE_OPTIONS "-include;${PSYZ}/include/common.h;-include;stdio.h")
set_property(SOURCE ${MGS_ROOT}/port/soft_render.c APPEND PROPERTY COMPILE_DEFINITIONS "SOFT_RASTER_IRAM=")
set_property(SOURCE ${MGS_ROOT}/port/soft_render.c APPEND PROPERTY COMPILE_OPTIONS "-O3;-fomit-frame-pointer")
set_property(SOURCE ${MGS_ROOT}/source/main/main.c APPEND PROPERTY COMPILE_DEFINITIONS "main=mgs_main")

execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)

emu_sdk_add_core(mgs
  VERSION "${version}"
  COMPAT
  ESPP logger task
  # (the game's statics between the markers: mgs_statics_*.c, first and last)
  SOURCES "${CMAKE_CURRENT_LIST_DIR}/mgs_statics_begin.c" ${MGS_C_SRCS}
          "${CMAKE_CURRENT_LIST_DIR}/mgs_statics_end.c"
          "${M}/src/mgs.cpp" "${M}/src/mgs_platform.cpp" "${CMAKE_CURRENT_LIST_DIR}/mgs_core.cpp"
          "${CMAKE_CURRENT_LIST_DIR}/bgr555.cpp" "${CMAKE_CURRENT_LIST_DIR}/bgr555.S"
  INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include" "${M}/include" "${M}/src" "${M}/shim"
               ${MGS_ROOT}/source ${MGS_ROOT}/source/include ${PSYZ}/include ${PSYZ}/src
  # (the Kconfig options the firmware sets: CONFIG_MGS_*)
  DEFINITIONS CONFIG_MGS_ENGINE=1 CONFIG_MGS_PPA_FILL=1 PSYZ_SOFT_FRONT=1 "CONFIG_MGS_START_STAGE=\"title\""
              "MGS_CORE_VERSION=\"${version}\""
  OPTIONS $<$<COMPILE_LANGUAGE:CXX>:-Wno-error>)
