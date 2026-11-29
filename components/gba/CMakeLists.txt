# GBA: gpSP, driven through its own libretro front end by a minimal libretro
# host in src/gba.cpp. With CONFIG_TAB5_EMU_GBA_DYNAREC its RISC-V dynamic
# recompiler (gpsp/riscv) runs the game; otherwise the interpreter.
set(GPSP gpsp)
set(GPSP_COMMON ${GPSP}/libretro/libretro-common)
set(GPSP_DYNAREC_SRCS)
if(CONFIG_TAB5_EMU_GBA_DYNAREC)
  set(GPSP_DYNAREC_SRCS ${GPSP}/cpu_threaded.c ${GPSP}/riscv/riscv_stub.S)
endif()
idf_component_register(
  SRCS
    ${GPSP}/main.c ${GPSP}/gba_memory.c ${GPSP}/savestate.c ${GPSP}/input.c ${GPSP}/sound.c
    ${GPSP}/cheats.c ${GPSP}/memmap.c ${GPSP}/serial.c ${GPSP}/gbp.c ${GPSP}/rfu.c
    ${GPSP}/serial_proto.c ${GPSP}/libretro/libretro.c ${GPSP}/gba_cc_lut.c
    ${GPSP}/video.cc ${GPSP}/cpu.cc ${GPSP}/open_gba_bios.c ${GPSP_DYNAREC_SRCS}
    ${GPSP_COMMON}/compat/compat_posix_string.c ${GPSP_COMMON}/compat/compat_strl.c
    ${GPSP_COMMON}/compat/fopen_utf8.c ${GPSP_COMMON}/encodings/encoding_utf.c
    ${GPSP_COMMON}/file/file_path.c ${GPSP_COMMON}/file/file_path_io.c
    ${GPSP_COMMON}/streams/file_stream.c ${GPSP_COMMON}/string/stdstring.c
    ${GPSP_COMMON}/time/rtime.c ${GPSP_COMMON}/vfs/vfs_implementation.c
    "src/gba.cpp"
  INCLUDE_DIRS "include"
  PRIV_INCLUDE_DIRS "${GPSP}" "${GPSP}/libretro" "${GPSP_COMMON}/include" "src"
  REQUIRES tab5-emu statistics shared_memory esp_mm
  LDFRAGMENTS "linker.lf"
)
# ROM cache: 1 MB blocks in PSRAM, enough for a 16 MB ROM (larger ones page
# in from the SD card, which stalls the emulation)
target_compile_definitions(${COMPONENT_LIB} PRIVATE __LIBRETRO__ ROM_BUFFER_SIZE=16)
# the core's static state (backup RAM, VRAM, ...) lives in PSRAM (see the
# post-build step; the CPU registers, IO registers, OAM and palette stay
# internal: ~5 KB the interpreter touches constantly); no gp-relative small
# data then
target_compile_options(${COMPONENT_LIB} PRIVATE
  "$<$<COMPILE_LANGUAGE:C,CXX>:-O3;-fno-strict-aliasing;-fjump-tables;-ftree-switch-conversion;-msmall-data-limit=0;-include;${CMAKE_CURRENT_LIST_DIR}/gpsp/retro_inline.h;-Wno-error;-w;-Wno-error=incompatible-pointer-types;-Wno-error=int-conversion;-Wno-error=implicit-function-declaration;-Wno-error=discarded-qualifiers>")
if(CONFIG_TAB5_EMU_GBA_DYNAREC)
  # the translation caches (PSRAM, per session: gpsp_jit_block_alloc in
  # src/gba.cpp) and a 64 KB branch hash (static, so held in PSRAM even while
  # another core runs; upstream's 256 KB only shortens the hash chains)
  target_compile_definitions(${COMPONENT_LIB} PRIVATE RISCV_ARCH HAVE_DYNAREC MMAP_JIT_CACHE
    ROM_TRANSLATION_CACHE_SIZE=2097152 RAM_TRANSLATION_CACHE_SIZE=393216 ROM_BRANCH_HASH_BITS=14)
endif()
# executing from flash, the core's code is part of the PSRAM code overlay
# (components/tab5-emu/overlay.ld)
include(${CMAKE_CURRENT_LIST_DIR}/../../tools/overlay.cmake)
tab5_overlay_args(gba overlay_args)
add_custom_command(TARGET ${COMPONENT_LIB} POST_BUILD
  COMMAND ${PYTHON} ${CMAKE_CURRENT_LIST_DIR}/../../tools/bss_to_psram.py
          ${CMAKE_OBJDUMP} ${CMAKE_OBJCOPY} $<TARGET_FILE:${COMPONENT_LIB}> ${overlay_args}
          --keep reg,reg_mode,spsr,cpu_ticks,io_registers,oam_ram,palette_ram,palette_ram_converted,oam_update_count
  COMMENT "Moving the GBA core's .bss to PSRAM"
  VERBATIM)
# the interpreter loop in internal RAM (see linker.lf and main/Kconfig.projbuild)
if(CONFIG_TAB5_EMU_GBA_CPU_IRAM)
  target_compile_definitions(${COMPONENT_LIB} PRIVATE GBA_CPU_IN_IRAM)
endif()
