# Sega 32X (and Mega Drive): PicoDrive (picodrive/, branch esp32p4) with the
# C 68000 (FAME) and Z80 (CZ80) cores and the SH-2 recompiler's RISC-V
# back end, driven by a small front end in port/
set(PD picodrive)
set(PD_SOURCES
  pico/pico.c pico/cart.c pico/memory.c pico/state.c pico/sek.c pico/z80if.c
  pico/videoport.c pico/draw2.c pico/draw.c pico/mode4.c pico/misc.c pico/eeprom.c
  pico/patch.c pico/debug.c pico/media.c pico/sms.c
  pico/cd/mcd.c pico/cd/memory.c pico/cd/sek.c pico/cd/cdc.c pico/cd/cdd.c
  pico/cd/cd_image.c pico/cd/cd_parse.c pico/cd/gfx.c pico/cd/gfx_dma.c pico/cd/misc.c
  pico/cd/pcm.c pico/cd/megasd.c
  pico/32x/32x.c pico/32x/memory.c pico/32x/draw.c pico/32x/sh2soc.c pico/32x/pwm.c
  pico/pico/pico.c pico/pico/memory.c pico/pico/xpcm.c
  pico/carthw/carthw.c pico/carthw/eeprom_spi.c
  pico/carthw/svp/svp.c pico/carthw/svp/memory.c pico/carthw/svp/ssp16.c
  pico/sound/sound.c pico/sound/resampler.c pico/sound/sn76496.c pico/sound/ym2612.c
  pico/sound/ym2413.c pico/sound/vgm.c pico/sound/mix.c
  cpu/fame/famec.c cpu/cz80/cz80.c
  cpu/drc/cmn.c cpu/sh2/sh2.c cpu/sh2/compiler.c cpu/sh2/mame/sh2pico.c
  # zipped roms and gzipped save states
  unzip/unzip.c
  zlib/gzio.c zlib/inffast.c zlib/inflate.c zlib/inftrees.c zlib/trees.c zlib/deflate.c
  zlib/crc32.c zlib/adler32.c zlib/zutil.c zlib/compress.c zlib/uncompr.c
  )
list(TRANSFORM PD_SOURCES PREPEND "${PD}/")

idf_component_register(
  SRCS ${PD_SOURCES} "port/src/pd_port.c" "port/src/sega32x.cpp"
  INCLUDE_DIRS "port/include"
  PRIV_INCLUDE_DIRS "${PD}" "${PD}/pico/sound" "${PD}/zlib"
  REQUIRES tab5-emu statistics hal
  )

target_compile_definitions(${COMPONENT_LIB} PRIVATE
  EMU_F68K _USE_CZ80
  # the 68000's RAM and VRAM from the heap (with the jump and flag tables, see
  # port/src/pd_port.c), not ~1 MB of .bss resident while no game uses them
  PICOMEM_ALLOC
  # the SH-2s on their own thread (core 1), chasing the 68000 (port/src/sega32x.cpp)
  P32X_SH2_THREAD P32X_PAR_AHEAD=977
  # the SH-2 recompiler: its code cache comes from PSRAM, flushed by the port
  DRC_SH2 DRC_NO_TCACHE_DEFAULT DRC_PLATFORM_CACHE_FLUSH "DRC_TCACHE_SIZE=(2*1024*1024)"
  # and its block tables, ~1 MB instead of ~5 MB (the oldest blocks recycle sooner)
  "DRC_MAX_BLOCKS=(4*1024)" "DRC_MAX_ENTRIES=(16*1024)" "DRC_MAX_LINKS=(8*1024)"
  "BLOCK_LIST_MAX_COUNT=(16*1024)"
  # the FM operators' level lookups in ~10 KB of tables instead of 213 KB
  YM2612_SMALL_TL
  )
target_compile_options(${COMPONENT_LIB} PRIVATE
  -O2 -fno-strict-aliasing -msmall-data-limit=0 -w -Wno-error
  # switch jump tables (IDF turns them off for code in IRAM; this is in the
  # PSRAM overlay) and no frame pointer setup in every small memory handler
  -fjump-tables -ftree-switch-conversion -fomit-frame-pointer -momit-leaf-frame-pointer
  -Wno-error=incompatible-pointer-types -Wno-error=int-conversion
  -Wno-error=implicit-function-declaration
  )
# the cold parts (loading, states, zlib, the add-ons a 32X game never uses)
# for size: the app partition is nearly full
set(PD_COLD ${PD_SOURCES})
# (and the SH-2 interpreter: the recompiler runs the 32X)
list(FILTER PD_COLD INCLUDE REGEX "/(cart|state|media|patch|debug|eeprom|sms|mode4|draw2)\\.c$|/pico/(cd|pico|carthw/svp)/|/(zlib|unzip)/|carthw|ym2413|vgm|sh2/mame")
set_source_files_properties(${PD_COLD} PROPERTIES COMPILE_OPTIONS "-Os")
# the core's static state in PSRAM like the other cores (see
# tools/bss_to_psram.py; keeping the CPU contexts internal measured no faster)
# and the big tables allocated while a game runs (PICOMEM_ALLOC etc.);
# executing from flash, the core's code is part of the PSRAM code overlay
# (components/tab5-emu/overlay.ld) and its initialised data goes to
# .ext_ram.data (.rodata is flash then: not writable)
include(${CMAKE_CURRENT_LIST_DIR}/../../tools/overlay.cmake)
tab5_overlay_args(picodrive overlay_args)
add_custom_command(TARGET ${COMPONENT_LIB} POST_BUILD
  COMMAND ${PYTHON} ${CMAKE_CURRENT_LIST_DIR}/../../tools/bss_to_psram.py
          ${CMAKE_OBJDUMP} ${CMAKE_OBJCOPY} $<TARGET_FILE:${COMPONENT_LIB}>
          --data --data-into=$<IF:$<BOOL:${CONFIG_SPIRAM_XIP_FROM_PSRAM}>,rodata,ext_ram> ${overlay_args}
  COMMENT "Moving PicoDrive's .bss and .data to PSRAM (and its code to the overlay)"
  VERBATIM)
# globals another core also defines (zlib's crc32, the Z80 entry points, the
# YM2612 state, ...; all the cores link into one image): renamed in this
# library, its glue included
add_custom_command(TARGET ${COMPONENT_LIB} POST_BUILD
  COMMAND ${CMAKE_OBJCOPY} --redefine-syms=${CMAKE_CURRENT_LIST_DIR}/symbol_renames.syms $<TARGET_FILE:${COMPONENT_LIB}>
  COMMENT "Renaming the globals another core also defines"
  VERBATIM)
# sampling profile of a run: idf.py -DPD_PROFILE=1 build (=0 to turn it off
# again); written to /sdcard/saves/32x_prof.txt when the game ends
if(PD_PROFILE)
  target_compile_definitions(${COMPONENT_LIB} PRIVATE PD_PROFILE=1 PD_SH2_STATS)
endif()
