# Star Wars Episode I: The Phantom Menace (PSX), natively: tpm-decomp
# (https://github.com/esp-cpp/tpm-decomp, submodule tpm-decomp/).
#
# With CONFIG_TPM_ENGINE, the game's executable is statically recompiled to C
# at configure time (tpm-decomp/tools/recomp.py) and built with tpm-decomp's
# runtime (BIOS, interrupts, DMA, CD-ROM, GPU ports) on psyz's software GPU,
# GTE and SPU. The executable is the user's own: CONFIG_TPM_EXE_PATH. Without
# it the component builds only the platform half (src/), which shows the
# game's load screens from the SD card.

set(TPM_DECOMP ${CMAKE_CURRENT_LIST_DIR}/tpm-decomp)
# psyz: the copy components/mgs already carries (same revision tpm-decomp pins)
set(TPM_PSYZ ${CMAKE_CURRENT_LIST_DIR}/../mgs/psyz)

set(TPM_SRCS "src/tpm.cpp" "src/tpm_files.cpp")
set(TPM_ENGINE_READY OFF)
set(TPM_GEN ${CMAKE_CURRENT_BINARY_DIR}/recomp)

if(CONFIG_TPM_ENGINE)
  idf_build_get_property(python PYTHON)
  if(NOT python)
    set(python python3)
  endif()
  # the disc image: the movie player overlay comes from it, and so does the
  # executable when there is none at CONFIG_TPM_EXE_PATH
  set(disc "${CONFIG_TPM_DISC_PATH}")
  if(disc)
    if(NOT IS_ABSOLUTE "${disc}")
      set(disc "${CMAKE_SOURCE_DIR}/${disc}")
    endif()
    if(EXISTS "${disc}")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${disc}")
    else()
      message(WARNING "tpm: ${disc} not found (CONFIG_TPM_DISC_PATH)")
      set(disc)
    endif()
  endif()
  set(exe "${CONFIG_TPM_EXE_PATH}")
  if(exe AND NOT IS_ABSOLUTE "${exe}")
    set(exe "${CMAKE_SOURCE_DIR}/${exe}")
  endif()
  if((NOT exe OR NOT EXISTS "${exe}") AND disc)
    set(exe ${CMAKE_CURRENT_BINARY_DIR}/disc/SLUS_008.84)
  endif()
  if(disc AND exe STREQUAL "${CMAKE_CURRENT_BINARY_DIR}/disc/SLUS_008.84"
     AND (NOT EXISTS "${exe}" OR "${disc}" IS_NEWER_THAN "${exe}"))
    execute_process(
      COMMAND ${python} ${TPM_DECOMP}/tools/extract_disc.py "${disc}" ${CMAKE_CURRENT_BINARY_DIR}/disc SLUS_008.84
      RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
      message(WARNING "tpm: could not extract SLUS_008.84 from ${disc}:\n${err}")
      file(REMOVE "${exe}")
    endif()
  endif()
  # only USA Rev 1 works: the recompiler's configuration names its addresses
  set(sha1_ok OFF)
  if(exe AND EXISTS "${exe}")
    file(SHA1 "${exe}" sha1)
    if(sha1 STREQUAL "02f73ad2115f2fbb5bd1880615db0f9ac7b5055c")
      set(sha1_ok ON)
    endif()
  endif()
  if(NOT exe OR NOT EXISTS "${exe}")
    message(WARNING "tpm: no SLUS_008.84: set CONFIG_TPM_DISC_PATH to your disc image (or "
                    "CONFIG_TPM_EXE_PATH to the executable). Building without the game; "
                    "the cart will show the load screens only")
  elseif(NOT sha1_ok)
    message(WARNING "tpm: ${exe} is not the USA Rev 1 executable (SLUS_008.84, sha1 "
                    "02f73ad2...): building without the game")
  elseif(NOT EXISTS "${TPM_PSYZ}/psyz/src/platform/soft_raster.inc.c")
    message(WARNING "tpm: psyz missing at ${TPM_PSYZ} (git submodule update --init components/mgs/psyz)")
  else()
    message(STATUS "tpm: ${exe}")
    set(disc_arg)
    if(disc)
      set(disc_arg --disc "${disc}")
    else()
      message(WARNING "tpm: no disc image (CONFIG_TPM_DISC_PATH): no movies")
    endif()
    # Re-run when the executable or the recompiler changes
    # the access sites that go to the scratchpad check it first
    set(sites ${TPM_DECOMP}/config/scratch_sites.us.txt)
    set(sites_arg)
    if(EXISTS "${sites}")
      set(sites_arg --scratch-sites "${sites}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
      "${exe}" "${TPM_DECOMP}/tools/recomp.py" "${TPM_DECOMP}/config/recomp_entries.us.txt"
      "${TPM_DECOMP}/recomp/hle.us.txt" "${sites}")
    execute_process(
      COMMAND ${python} ${TPM_DECOMP}/tools/recomp.py "${exe}" ${TPM_GEN} --files 16 ${sites_arg} ${disc_arg}
      RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(rc EQUAL 0)
      set(TPM_ENGINE_READY ON)
      string(REGEX MATCH "recomp: [0-9]+ functions[^\n]*" summary "${err}")
      message(STATUS "tpm: ${summary}")
    else()
      message(WARNING "tpm: recompiling ${exe} failed:\n${err}")
    endif()
  endif()
endif()

if(TPM_ENGINE_READY)
  list(APPEND TPM_SRCS "src/tpm_engine.cpp")
endif()

idf_component_register(
  SRCS ${TPM_SRCS}
  INCLUDE_DIRS "include"
  PRIV_INCLUDE_DIRS "src" "${TPM_DECOMP}/recomp/runtime"
  REQUIRES tab5-emu
  PRIV_REQUIRES esp_timer heap statistics shared_memory esp_app_format
)

# executing from flash, the cart's code and the recompiled game (the bundle,
# below) run from PSRAM: 3 MB of generated code is too slow from flash. They
# get a PSRAM range of their own, mapped while TPM runs
# (components/tab5-emu/overlay.ld, src/overlay.c), not the shared overlay.
# release_arena() runs while another game launches: it stays in flash.
include(${CMAKE_CURRENT_LIST_DIR}/../../tools/overlay.cmake)
tab5_overlay_args(tpm tpm_overlay_args "^_ZN3tpm(6engine)?13release_arenaEv$")
idf_build_get_property(tpm_python PYTHON)
if(tpm_overlay_args)
  add_custom_command(TARGET ${COMPONENT_LIB} POST_BUILD
    COMMAND ${tpm_python} ${CMAKE_CURRENT_LIST_DIR}/../../tools/bss_to_psram.py
            ${CMAKE_OBJDUMP} ${CMAKE_OBJCOPY} $<TARGET_FILE:${COMPONENT_LIB}> ${tpm_overlay_args} --no-bss
    COMMENT "Putting the TPM cart's code into the PSRAM code overlay"
    VERBATIM)
endif()

if(TPM_ENGINE_READY)
  target_compile_definitions(${COMPONENT_LIB} PRIVATE TPM_HAVE_ENGINE)

  # ---- the game + runtime + the psyz pieces it uses, as one library ----
  set(rt ${TPM_DECOMP}/recomp/runtime)
  file(GLOB rt_srcs ${rt}/*.c)
  file(GLOB gen_srcs ${TPM_GEN}/recomp_*.c)
  # (the GTE is the runtime's own: rt_gte.c); psyz_mcd.c: the memory card's image file
  set(psyz_srcs ${TPM_PSYZ}/psyz/src/psyz/psyz_spu.c ${TPM_PSYZ}/psyz/src/psyz/psyz_mcd.c)
  add_library(tpm_rt STATIC ${gen_srcs} ${rt_srcs} ${psyz_srcs})
  idf_build_get_property(config_dir CONFIG_DIR)
  target_include_directories(tpm_rt PRIVATE
    ${rt} ${TPM_GEN} ${TPM_PSYZ}/psyz/include ${TPM_PSYZ}/psyz/src
    ${TPM_PSYZ}/decomp/src/libspu ${config_dir})
  # IDF's own flags (the arch flags come with the toolchain file)
  idf_build_get_property(idf_opts COMPILE_OPTIONS GENERATOR_EXPRESSION)
  idf_build_get_property(idf_c_opts C_COMPILE_OPTIONS GENERATOR_EXPRESSION)
  idf_build_get_property(idf_defs COMPILE_DEFINITIONS GENERATOR_EXPRESSION)
  target_compile_options(tpm_rt PRIVATE ${idf_opts} ${idf_c_opts})
  target_compile_definitions(tpm_rt PRIVATE ${idf_defs} ESP_PLATFORM)
  target_link_libraries(tpm_rt PRIVATE idf::heap idf::esp_hw_support idf::esp_common idf::esp_rom
                                       idf::freertos idf::log)
  #   -O2                   the game's code: speed over the IDF's size setting
  #   -fno-strict-aliasing  guest memory is read through any type
  #   -msmall-data-limit=0  nothing in PSRAM may be addressed gp-relative
  #   -ffixed-s11           s11 holds the guest RAM's address for the game's code
  #                         (RT_RAM_REG): nothing in the bundle may use it
  target_compile_options(tpm_rt PRIVATE -O2 -w -fno-strict-aliasing -msmall-data-limit=0
                                        -Wno-error -ffixed-s11)
  target_compile_definitions(tpm_rt PRIVATE RT_RAM_REG=s11)
  # psyz's rasterizer is in the MGS port too: the one global the engine sets
  # (the PPA fill hook) is renamed here so the two copies don't collide
  target_compile_definitions(tpm_rt PRIVATE psyz_fill_hook=tpm_psyz_fill_hook)
  # ...and its gouraud rows on the P4's vector unit left out: TPM's are too
  # short (8 pixels on average) for the kernel to pay for itself
  target_compile_definitions(tpm_rt PRIVATE SOFT_RASTER_NO_PIE)
  # the generated functions are huge and short of registers: scheduling
  # that minds the pressure (-1%; without the scheduling pass, +2%), and s0
  # for the code instead of a frame pointer (-0.5%)
  set_property(SOURCE ${gen_srcs} APPEND PROPERTY COMPILE_OPTIONS "-fsched-pressure;-fomit-frame-pointer")
  # the rasterizer's inner loops decide the frame rate; they run from
  # PSRAM-XIP, not IRAM (the runtime's default, as in the MGS port: internal
  # RAM is what the boot-time DMA reserve and the HAL need)
  set_property(SOURCE ${rt}/rt_gpu.c APPEND PROPERTY COMPILE_OPTIONS "-O3;-fomit-frame-pointer")
  # ...as are the SPU's per-sample loop and the GTE's commands, on the game's
  # thread
  set_property(SOURCE ${TPM_PSYZ}/psyz/src/psyz/psyz_spu.c ${rt}/rt_gte.c APPEND PROPERTY
               COMPILE_OPTIONS "-O3;-fomit-frame-pointer")

  # ---- hide it: components/mgs links its own psyz, with the same names ----
  # One relocatable object with only the runtime's API left global.
  set(bundle ${CMAKE_CURRENT_BINARY_DIR}/tpm_rt_bundle.o)
  # tpm_rt.ld gathers the statics: .bss to PSRAM, both bracketed for the
  # reset between launches (-d: COMMON symbols get their space here)
  add_custom_command(OUTPUT ${bundle}
    COMMAND ${CMAKE_C_COMPILER} -nostdlib -r -Wl,-d -Wl,-T,${CMAKE_CURRENT_LIST_DIR}/tpm_rt.ld
            -Wl,--whole-archive $<TARGET_FILE:tpm_rt> -Wl,--no-whole-archive -o ${bundle}.r.o
    COMMAND ${CMAKE_OBJCOPY} --keep-global-symbols=${CMAKE_CURRENT_LIST_DIR}/tpm_rt.keep
            ${bundle}.r.o ${bundle}
    COMMAND ${tpm_python} ${CMAKE_CURRENT_LIST_DIR}/../../tools/bss_to_psram.py
            ${CMAKE_OBJDUMP} ${CMAKE_OBJCOPY} ${bundle} ${tpm_overlay_args} --no-bss
    DEPENDS tpm_rt ${CMAKE_CURRENT_LIST_DIR}/tpm_rt.keep ${CMAKE_CURRENT_LIST_DIR}/tpm_rt.ld
            ${CMAKE_CURRENT_LIST_DIR}/../../tools/bss_to_psram.py
    VERBATIM)
  add_custom_target(tpm_rt_bundle DEPENDS ${bundle})
  add_dependencies(${COMPONENT_LIB} tpm_rt_bundle)
  target_link_libraries(${COMPONENT_LIB} PRIVATE ${bundle})

  # bring-up: a GPU recording to replay as a benchmark (TPM_GPU_BENCH_FILE)
  if(NOT "${CONFIG_TPM_GPU_BENCH_FILE}" STREQUAL "")
    configure_file("${CONFIG_TPM_GPU_BENCH_FILE}" ${CMAKE_CURRENT_BINARY_DIR}/gpubench.bin COPYONLY)
    target_add_binary_data(${COMPONENT_LIB} ${CMAKE_CURRENT_BINARY_DIR}/gpubench.bin BINARY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TPM_GPU_BENCH=1)
  endif()
endif()
