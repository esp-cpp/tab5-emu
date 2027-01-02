# Quake (esp-cpp/quakegeneric: id Software's WinQuake as erysdren's
# quakegeneric, with Espressif's ESP32-P4 changes) as an emulator-SDK core:
# one file, quake.core. The engine is the submodule ../quakegeneric; its
# platform layer here (quake_glue.c, quake_core.cpp). GPL-2.0, as the engine.
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/quake.core
cmake_minimum_required(VERSION 3.20)
project(quake-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(Q "${CMAKE_CURRENT_LIST_DIR}/../quakegeneric/source")

# the render size: 2.5 x on the Tab5's 1280 x 720 (the PPA scales in 1/16 steps)
set(QUAKE_WIDTH 512 CACHE STRING "the render width")
set(QUAKE_HEIGHT 288 CACHE STRING "the render height")

# the engine (quakegeneric's sources less its platform files: sys_null.c,
# in_null.c and quakegeneric.c are quake_glue.c here; no network but the
# loopback a local game uses)
set(engine
  chase.c cl_demo.c cl_input.c cl_main.c cl_parse.c cl_tent.c cmd.c common.c console.c crc.c cvar.c
  d_edge.c d_fill.c d_init.c d_modech.c d_part.c d_polyse.c d_scan.c d_sky.c d_sprite.c d_surf.c d_vars.c
  d_zpoint.c draw.c host_cmd.c host.c keys.c loc.c mathlib.c menu.c model.c net_loop.c net_main.c net_none.c
  net_vcr.c nonintel.c pr_cmds.c pr_edict.c pr_exec.c r_aclip.c r_alias.c r_bsp.c r_draw.c r_edge.c
  r_efrag.c r_light.c r_main.c r_misc.c r_part.c r_sky.c r_sprite.c r_surf.c r_vars.c sbar.c screen.c
  snd_dma.c snd_mem.c snd_mix.c sv_main.c sv_move.c sv_phys.c sv_user.c vid_null.c view.c wad.c world.c
  zone.c)
list(TRANSFORM engine PREPEND "${Q}/")
# (Quake's CD audio as files: cd_sdk.c in place of cd_null.c, quake_music.cpp
# streaming them; stb_vorbis for the .ogg ones, the JK core's copy)
set(vorbis "${CMAKE_CURRENT_LIST_DIR}/../../jk/third_party")
set_source_files_properties("${vorbis}/stb_vorbis.c" "${CMAKE_CURRENT_LIST_DIR}/quake_music.cpp" PROPERTIES
  COMPILE_DEFINITIONS "STB_VORBIS_NO_PUSHDATA_API;STB_VORBIS_MAX_CHANNELS=2")
# the engine's heap is the core's (quake_core.cpp: freed with the game)
set_source_files_properties(${engine} "${CMAKE_CURRENT_LIST_DIR}/quake_glue.c" PROPERTIES COMPILE_DEFINITIONS
  "malloc=qsdk_malloc;calloc=qsdk_calloc;realloc=qsdk_realloc;free=qsdk_free")

execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${Q}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
# (what the console's "version" says: the version, not when it was built: the
# same sources give the same core file)
set_property(SOURCE "${Q}/host.c" "${Q}/host_cmd.c" APPEND PROPERTY COMPILE_DEFINITIONS
  "__TIME__=\"quake.core\"" "__DATE__=\"${version}\"")
emu_sdk_add_core(quake
  VERSION "${version}"
  SOURCES ${engine} "${CMAKE_CURRENT_LIST_DIR}/quake_glue.c" "${CMAKE_CURRENT_LIST_DIR}/quake_core.cpp"
          "${CMAKE_CURRENT_LIST_DIR}/cd_sdk.c" "${CMAKE_CURRENT_LIST_DIR}/quake_music.cpp" "${vorbis}/stb_vorbis.c"
  INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/include" "${Q}" "${vorbis}"
  DEFINITIONS "QUAKEGENERIC_RES_X=${QUAKE_WIDTH}" "QUAKEGENERIC_RES_Y=${QUAKE_HEIGHT}" QUAKEGENERIC_NO_SOCKETS
              "QUAKE_CORE_VERSION=\"${version}\""
  # (C11: Quake's qboolean enum names false and true, C23's keywords; and the
  # engine's own warnings are many and old)
  OPTIONS $<$<COMPILE_LANGUAGE:C>:-std=gnu11> $<$<COMPILE_LANGUAGE:C>:-w>)
