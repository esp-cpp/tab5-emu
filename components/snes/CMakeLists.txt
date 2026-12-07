# SNES: snes9x2005 (libretro fork of Snes9x 1.43 / CATSFC), driven without
# libretro by src/snes_glue.c + src/snes.cpp
set(SNES_CORE snes9x2005/source)
file(GLOB SNES_CORE_SRCS ${CMAKE_CURRENT_LIST_DIR}/${SNES_CORE}/*.c)
# files that are #included by others, and the non-blargg APU
list(FILTER SNES_CORE_SRCS EXCLUDE REGEX "(dsp1emu|dsp2emu|dsp4emu|apu|soundux|spc700)\\.c$")
idf_component_register(
  SRCS ${SNES_CORE_SRCS} "src/snes_glue.c" "src/snes.cpp"
       # the drawing on both cores: the records, and the renderer's second instance
       "src/snes_r1_rec.c" "src/r1_play.c" "src/r1_gfx.c" "src/r1_tile.c" "src/r1_clip.c"
  INCLUDE_DIRS "include"
  PRIV_INCLUDE_DIRS "${SNES_CORE}" "snes9x2005/libretro-common/include" "src"
  REQUIRES tab5-emu statistics shared_memory
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE USE_BLARGG_APU LOAD_FROM_MEMORY LAGFIX __LIBRETRO__ SNES_HOST_ROM_ALLOC)
# the core's ~700 KB of static state lives in PSRAM (its .bss is renamed to the
# PSRAM section after the archive is built); no gp-relative small data then
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fno-strict-aliasing -fjump-tables -ftree-switch-conversion -msmall-data-limit=0
  -Wno-error -w -Wno-error=incompatible-pointer-types -Wno-error=int-conversion -Wno-error=implicit-function-declaration -Wno-error=discarded-qualifiers)
# the renderer (tile and background loops) at -O3: ~5% faster frames; the
# whole core at -O3 is slower (the larger code misses in the instruction cache)
set_source_files_properties(${SNES_CORE}/tile.c ${SNES_CORE}/gfx.c src/r1_tile.c src/r1_gfx.c PROPERTIES COMPILE_OPTIONS "-O3")
# executing from flash, the core's code is part of the PSRAM code overlay
# (components/tab5-emu/overlay.ld)
include(${CMAKE_CURRENT_LIST_DIR}/../../tools/overlay.cmake)
tab5_overlay_args(snes overlay_args)
add_custom_command(TARGET ${COMPONENT_LIB} POST_BUILD
  COMMAND ${PYTHON} ${CMAKE_CURRENT_LIST_DIR}/../../tools/bss_to_psram.py
          ${CMAKE_OBJDUMP} ${CMAKE_OBJCOPY} $<TARGET_FILE:${COMPONENT_LIB}> ${overlay_args}
          --keep CPU,ICPU,PPU,IPPU,Settings,r1_PPU,r1_IPPU,GSU
  COMMENT "Moving the SNES core's .bss to PSRAM (CPU / PPU state stays internal)"
  VERBATIM)
