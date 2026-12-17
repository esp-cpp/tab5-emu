# 32X / Genesis (PicoDrive) as an emulator-SDK core: one file, 32x.core,
# which runs on any firmware with the SDK (esp-cpp/emu-sdk 1.7: the SH-2
# recompiler's code in the SDK's code memory, the run-ahead a game's own
# setting). The glue (../port: the SH-2s on core 0, the 68000 and the rest on
# core 1) builds on emu-sdk's compat layer (COMPAT), with its SDK paths.
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/32x.core
cmake_minimum_required(VERSION 3.20)
project(32x-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(P "${CMAKE_CURRENT_LIST_DIR}/..")
set(PD "${P}/picodrive")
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
execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)

emu_sdk_add_core(32x
  VERSION "${version}"
  COMPAT
  SOURCES ${PD_SOURCES} "${P}/port/src/pd_port.c" "${P}/port/src/sega32x.cpp"
          "${CMAKE_CURRENT_LIST_DIR}/sega32x_core.cpp"
  INCLUDE_DIRS "${P}/port/include" "${PD}" "${PD}/pico/sound" "${PD}/zlib"
  # (as the firmware builds it: see ../CMakeLists.txt for what each is)
  DEFINITIONS EMU_F68K _USE_CZ80 PICOMEM_ALLOC P32X_SH2_THREAD P32X_PAR_AHEAD=977
              DRC_SH2 DRC_NO_TCACHE_DEFAULT DRC_PLATFORM_CACHE_FLUSH "DRC_TCACHE_SIZE=(2*1024*1024)"
              "DRC_MAX_BLOCKS=(4*1024)" "DRC_MAX_ENTRIES=(16*1024)" "DRC_MAX_LINKS=(8*1024)"
              "BLOCK_LIST_MAX_COUNT=(16*1024)" YM2612_SMALL_TL "SEGA32X_CORE_VERSION=\"${version}\""
  OPTIONS -O2 -fno-strict-aliasing -w -fjump-tables -ftree-switch-conversion -fomit-frame-pointer
          -momit-leaf-frame-pointer
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=incompatible-pointer-types>
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=int-conversion>
          $<$<COMPILE_LANGUAGE:C>:-Wno-error=implicit-function-declaration>)
