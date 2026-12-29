# Star Wars Episode I: The Phantom Menace as an emulator-SDK core: one file,
# tpm.core. There is nothing of the game in it: when it starts, it translates
# the executable (SLUS_008.84) on the player's own disc image to the P4's
# machine code (tpm-decomp's recomp/rv), and runs it on tpm-decomp's runtime,
# with psyz's drawing and sound.
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> -DEMU_SDK_ESPP_DIR=<espp> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/tpm.core
#
# The settings are ../Kconfig's, by the same names less CONFIG_ (the firmware's
# build passes its menuconfig's: ../../../CMakeLists.txt).
cmake_minimum_required(VERSION 3.20)
project(tpm-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(T "${CMAKE_CURRENT_LIST_DIR}/..")
set(TPM_DECOMP ${T}/tpm-decomp)
set(TPM_PSYZ ${T}/../mgs/psyz)
set(MGS_SDK ${T}/../mgs/mgs_reversing/sdk) # (the picture's colours, the board's calls)
set(TPM_GPU_BENCH_FILE "" CACHE FILEPATH "test: a GPU recording to embed and replay")
set(tpm_numbers MOVIES=1 GPU_WORKERS=1 PPA_FILL=1 FRAMESKIP=2 TEST_PAUSE_VBLANK=0
                SERIAL_SCREENSHOT_SECONDS=0 SERIAL_FULL_SHOT_VBLANK=0 GPU_TRACE_VBLANK=0 PROFILE_VBLANK=0
                BENCH_FROM=0 BENCH_TO=0)
set(tpm_strings TEST_STATE AUTOPRESS)
set(config_defs)
foreach(nv ${tpm_numbers})
  string(REPLACE "=" ";" nv "${nv}")
  list(GET nv 0 n)
  list(GET nv 1 v)
  set(TPM_${n} ${v} CACHE STRING "")
  list(APPEND config_defs "CONFIG_TPM_${n}=${TPM_${n}}")
endforeach()
foreach(n ${tpm_strings})
  set(TPM_${n} "" CACHE STRING "")
  list(APPEND config_defs "CONFIG_TPM_${n}=\"${TPM_${n}}\"")
endforeach()

set(rt ${TPM_DECOMP}/recomp/runtime)
set(rv ${TPM_DECOMP}/recomp/rv)
file(GLOB rt_srcs ${rt}/*.c)
set(rv_srcs ${rv}/rv_rt.c ${rv}/rv_xlate.c)
set(psyz_srcs ${TPM_PSYZ}/psyz/src/psyz/psyz_spu.c ${TPM_PSYZ}/psyz/src/psyz/psyz_mcd.c)
# the runtime's statics, which are put back between launches and are part of
# save states, are between the markers (tpm_statics_*.c); the translated code
# (rv_mem.c) is outside: it is the same in every run
set(game "${CMAKE_CURRENT_LIST_DIR}/tpm_statics_begin.c" ${rv_srcs} ${rt_srcs} ${psyz_srcs}
         "${CMAKE_CURRENT_LIST_DIR}/tpm_statics_end.c" ${rv}/rv_mem.c)
set_source_files_properties(${game} PROPERTIES
  COMPILE_OPTIONS "-w;-fno-strict-aliasing;-Wno-error"
  COMPILE_DEFINITIONS "RT_RV;psyz_fill_hook=tpm_psyz_fill_hook;SOFT_RASTER_NO_PIE;ESP_PLATFORM")
# the game's functions that are decompiled (recomp/native.us.txt), and guest RAM
# with the game's names for what is in it (outside the statics too: the save
# states hold it by itself). It has to be at a multiple of 2 MB in the first 4
# of the core's window (rv.h): first in the link, it is where .bss starts,
# which its alignment puts at the second MB pair (what is between the image and
# there is not used)
file(GLOB native_srcs ${TPM_DECOMP}/src/*.c)
set_source_files_properties(${native_srcs} PROPERTIES
  COMPILE_OPTIONS "-w;-fno-strict-aliasing;-fwrapv;-Wno-error;-fomit-frame-pointer"
  COMPILE_DEFINITIONS "TPM_PORT;NON_MATCHING;main=tpm_main"
  INCLUDE_DIRECTORIES "${TPM_DECOMP}/include;${rt};${rv}")
set(guest_ram ${rv}/rv_syms_us.S)
# (psyz's headers for these only: its setjmp.h is the PSX's, which the glue
# must not get)
set_property(SOURCE ${game} APPEND PROPERTY INCLUDE_DIRECTORIES ${rt} ${rv} ${TPM_PSYZ}/psyz/include
             ${TPM_PSYZ}/psyz/src ${TPM_PSYZ}/decomp/src/libspu)
set_property(SOURCE ${rv_srcs} APPEND PROPERTY COMPILE_OPTIONS "-fomit-frame-pointer")
set_property(SOURCE ${rt}/rt_gpu.c ${TPM_PSYZ}/psyz/src/psyz/psyz_spu.c ${rt}/rt_gte.c APPEND PROPERTY
             COMPILE_OPTIONS "-O3;-fomit-frame-pointer")
set(glue "${T}/src/tpm_engine.cpp")
set(defs RT_RV)
# (test: a GPU recording, replayed when the game starts)
if(TPM_GPU_BENCH_FILE)
  configure_file("${TPM_GPU_BENCH_FILE}" ${CMAKE_CURRENT_BINARY_DIR}/gpubench.bin COPYONLY)
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/gpubench.S
       "  .section .rodata.gpubench, \"a\"\n  .balign 4\n"
       "  .global _binary_gpubench_bin_start\n  .global _binary_gpubench_bin_end\n"
       "_binary_gpubench_bin_start:\n  .incbin \"${CMAKE_CURRENT_BINARY_DIR}/gpubench.bin\"\n"
       "_binary_gpubench_bin_end:\n")
  set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/gpubench.S PROPERTIES OBJECT_DEPENDS
                              ${CMAKE_CURRENT_BINARY_DIR}/gpubench.bin)
  list(APPEND glue ${CMAKE_CURRENT_BINARY_DIR}/gpubench.S)
  list(APPEND defs TPM_GPU_BENCH=1)
endif()

execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)

emu_sdk_add_core(tpm
  VERSION "${version}"
  COMPAT
  ESPP logger task
  SOURCES ${guest_ram} ${game} ${native_srcs} ${glue} "${CMAKE_CURRENT_LIST_DIR}/tpm_core.cpp"
          "${MGS_SDK}/bgr555.cpp" "${MGS_SDK}/bgr555.S"
  INCLUDE_DIRS "${MGS_SDK}/include" "${T}/src" ${rt}
  DEFINITIONS ${defs} ${config_defs} "TPM_CORE_VERSION=\"${version}\""
  OPTIONS $<$<COMPILE_LANGUAGE:CXX>:-Wno-error>)
