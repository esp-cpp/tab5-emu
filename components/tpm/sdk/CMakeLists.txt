# Star Wars Episode I: The Phantom Menace (tpm-decomp's static recompilation
# of YOUR executable, SLUS_008.84, on psyz) as an emulator-SDK core: one file,
# tpm.core, made from your game, for your card only. Without the executable
# the core shows the game's load screens only (as the firmware build did).
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> -DEMU_SDK_ESPP_DIR=<espp> \
#         -DTPM_DISC_PATH=<your disc image> [-DTPM_EXE_PATH=<SLUS_008.84>] \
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
set(TPM_GEN ${CMAKE_CURRENT_BINARY_DIR}/recomp)
set(TPM_ENGINE 1 CACHE STRING "build the game (0: the load screens only)")
set(TPM_DISC_PATH "" CACHE FILEPATH "your disc image (.bin, USA Rev 1)")
set(TPM_EXE_PATH "" CACHE FILEPATH "your SLUS_008.84 (else taken from the disc image)")
set(TPM_GPU_BENCH_FILE "" CACHE FILEPATH "test: a GPU recording to embed and replay")
set(tpm_numbers MOVIES=1 SLIDE_SECONDS=4 GPU_WORKERS=1 PPA_FILL=1 FRAMESKIP=2 TEST_PAUSE_VBLANK=0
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
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# the recompilation: YOUR executable, checked; taken from your disc image when
# it is not there
set(engine OFF)
set(TPM_EXE "${TPM_EXE_PATH}")
set(TPM_DISC "${TPM_DISC_PATH}")
if(NOT TPM_ENGINE)
  set(TPM_EXE)
elseif((NOT TPM_EXE OR NOT EXISTS "${TPM_EXE}") AND TPM_DISC AND EXISTS "${TPM_DISC}")
  set(extracted ${CMAKE_CURRENT_BINARY_DIR}/disc/SLUS_008.84)
  if(NOT EXISTS "${extracted}" OR "${TPM_DISC}" IS_NEWER_THAN "${extracted}")
    execute_process(
      COMMAND ${Python3_EXECUTABLE} ${TPM_DECOMP}/tools/extract_disc.py "${TPM_DISC}" ${CMAKE_CURRENT_BINARY_DIR}/disc
              SLUS_008.84
      RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
      message(WARNING "tpm: could not extract SLUS_008.84 from ${TPM_DISC}:\n${err}")
    endif()
  endif()
  if(EXISTS "${extracted}")
    set(TPM_EXE "${extracted}")
  endif()
endif()
if(TPM_EXE AND EXISTS "${TPM_EXE}")
  file(SHA1 "${TPM_EXE}" sha1)
  if(NOT sha1 STREQUAL "02f73ad2115f2fbb5bd1880615db0f9ac7b5055c")
    message(WARNING "tpm: ${TPM_EXE} is not the USA Rev 1 executable: building without the game")
  else()
    set(disc_arg)
    if(TPM_DISC AND EXISTS "${TPM_DISC}")
      set(disc_arg --disc "${TPM_DISC}")
    else()
      message(WARNING "tpm: no disc image (TPM_DISC_PATH): no movies")
    endif()
    set(sites ${TPM_DECOMP}/config/scratch_sites.us.txt)
    set(sites_arg)
    if(EXISTS "${sites}")
      set(sites_arg --scratch-sites "${sites}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TPM_EXE}" "${TPM_DECOMP}/tools/recomp.py"
                 "${TPM_DECOMP}/config/recomp_entries.us.txt" "${TPM_DECOMP}/recomp/hle.us.txt" "${sites}")
    execute_process(
      COMMAND ${Python3_EXECUTABLE} ${TPM_DECOMP}/tools/recomp.py "${TPM_EXE}" ${TPM_GEN} --files 16 ${sites_arg}
              ${disc_arg}
      RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
    if(rc EQUAL 0)
      set(engine ON)
    else()
      message(WARNING "tpm: recompiling ${TPM_EXE} failed:\n${err}")
    endif()
  endif()
elseif(TPM_ENGINE)
  message(WARNING "tpm: no SLUS_008.84: set TPM_DISC_PATH to your disc image (or TPM_EXE_PATH to the "
                  "executable). Building without the game: the core shows the load screens only")
endif()

set(glue "${T}/src/tpm.cpp" "${T}/src/tpm_files.cpp")
set(game)
set(defs)
if(engine)
  set(rt ${TPM_DECOMP}/recomp/runtime)
  file(GLOB rt_srcs ${rt}/*.c)
  file(GLOB gen_srcs ${TPM_GEN}/recomp_*.c)
  set(psyz_srcs ${TPM_PSYZ}/psyz/src/psyz/psyz_spu.c ${TPM_PSYZ}/psyz/src/psyz/psyz_mcd.c)
  set(game ${gen_srcs} ${rt_srcs} ${psyz_srcs})
  # (as the firmware builds them: ../CMakeLists.txt's tpm_rt)
  set_source_files_properties(${game} PROPERTIES
    COMPILE_OPTIONS "-w;-fno-strict-aliasing;-Wno-error;-ffixed-s11"
    COMPILE_DEFINITIONS "RT_RAM_REG=s11;psyz_fill_hook=tpm_psyz_fill_hook;SOFT_RASTER_NO_PIE;ESP_PLATFORM")
  # (psyz's headers for these only: its setjmp.h is the PSX's, which the glue
  # must not get)
  set_property(SOURCE ${game} APPEND PROPERTY INCLUDE_DIRECTORIES ${TPM_GEN} ${TPM_PSYZ}/psyz/include
               ${TPM_PSYZ}/psyz/src ${TPM_PSYZ}/decomp/src/libspu)
  set_property(SOURCE ${gen_srcs} APPEND PROPERTY COMPILE_OPTIONS "-fsched-pressure;-fomit-frame-pointer")
  set_property(SOURCE ${rt}/rt_gpu.c ${TPM_PSYZ}/psyz/src/psyz/psyz_spu.c ${rt}/rt_gte.c APPEND PROPERTY
               COMPILE_OPTIONS "-O3;-fomit-frame-pointer")
  list(APPEND glue "${T}/src/tpm_engine.cpp")
  set(defs TPM_HAVE_ENGINE)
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
  message(STATUS "tpm: the game from ${TPM_EXE}")
endif()

execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
# (the load screens only: tools/post_link.py lists such a core as a placeholder,
# which the link's hosts never copy over one made from a disc)
if(NOT engine)
  set(version "no game: ${version}")
endif()

emu_sdk_add_core(tpm
  VERSION "${version}"
  COMPAT
  ESPP logger task
  # (the game's statics between the markers: tpm_statics_*.c, first and last)
  SOURCES "${CMAKE_CURRENT_LIST_DIR}/tpm_statics_begin.c" ${game} "${CMAKE_CURRENT_LIST_DIR}/tpm_statics_end.c"
          ${glue} "${CMAKE_CURRENT_LIST_DIR}/tpm_core.cpp"
  INCLUDE_DIRS "${T}/../mgs/sdk/include" "${T}/include" "${T}/src" ${TPM_DECOMP}/recomp/runtime
  DEFINITIONS ${defs} CONFIG_TPM_ENGINE=1 ${config_defs} "TPM_CORE_VERSION=\"${version}\""
  OPTIONS $<$<COMPILE_LANGUAGE:CXX>:-Wno-error>)
