# A PC (hchunhui/tiny386: an i386 PC emulator, BSD-3-Clause) as an
# emulator-SDK core: one file, pc.core. The emulator is the submodule
# ../tiny386 (its machine: the CPU, the chipset, VGA, IDE, Sound Blaster 16,
# AdLib, PS/2), its platform layer here (pc_glue.c, pc_core.cpp). The BIOS and
# VGA BIOS (SeaBIOS, with tiny386's patch) and the disks are files on the card.
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/pc.core
cmake_minimum_required(VERSION 3.20)
project(pc-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(T "${CMAKE_CURRENT_LIST_DIR}/../tiny386")

# the machine (tiny386's sources less its hosts' main loops, the KVM and
# amd64 CPUs and the terminal)
set(machine
  pc.c fast/fast.c fpu.c i8042.c i8254.c i8259.c i8257.c ide.c ini.c misc.c pci.c vga.c vgafont.c ne2000.c
  sb16.c pcspk.c adlib.c fmopl.c diskundo.c)
list(TRANSFORM machine PREPEND "${T}/")
# its heap and files are the core's (pc_core.cpp: freed and closed with the
# game; tiny386 has no teardown)
set_source_files_properties(${machine} "${CMAKE_CURRENT_LIST_DIR}/pc_glue.c" "${CMAKE_CURRENT_LIST_DIR}/pc_keep.c" PROPERTIES COMPILE_DEFINITIONS
  "malloc=psdk_malloc;calloc=psdk_calloc;realloc=psdk_realloc;free=psdk_free;strdup=psdk_strdup;fopen=psdk_fopen;fclose=psdk_fclose")
# (the interpreter, the VGA and the machine's step: tiny386's ESP32 build
# has them at -O3)
set_source_files_properties("${T}/fast/fast.c" "${T}/vga.c" "${T}/pc.c" PROPERTIES COMPILE_OPTIONS "-O3")
# (the OPL's tables made as it starts, in the heap: an ESP32 build has them
# generated beforehand, fmopl.inc)
set_source_files_properties("${T}/fmopl.c" PROPERTIES COMPILE_OPTIONS "-UBUILD_ESP32;-fsingle-precision-constant")
# (the NE2000 without the ESP32 port's Wi-Fi: no network; the PS/2 queues
# without their locks: the keys and mouse come in on the machine's task)
set_source_files_properties("${T}/ne2000.c" "${T}/i8042.c" PROPERTIES COMPILE_OPTIONS "-UBUILD_ESP32")

execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${T}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
emu_sdk_add_core(pc
  VERSION "${version}"
  SOURCES ${machine} "${CMAKE_CURRENT_LIST_DIR}/pc_glue.c" "${CMAKE_CURRENT_LIST_DIR}/pc_core.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/win_shell.c" "${CMAKE_CURRENT_LIST_DIR}/pc_keep.c"
  INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/include" "${T}"
  # (as tiny386's ESP32 build: 16-bit frames drawn whole, the FPU, the OPL;
  # BUILD_ESP32: its memory layout, 512 instructions a step)
  # (IRAM_ATTR_CPU_EXEC1: the interpreter's loop, which a board puts in IRAM if it
  # can: too big for a core's internal RAM)
  # (the fast path, its pre-decoded blocks (2.4 MB of them at least, more if the guest's RAM leaves more: pc_glue.c;
  # 1.4 MB of it for the blocks the recompiler took), and the recompiler for them: 1 MB of code, which jal
  # reaches; IDE_ENABLE_WRITE_GATHER: a command's sectors written to the card at once - Windows 95 swapping
  # sector by sector took up to 40% of the time; IDE_ENABLE_READ_GATHER: and a read command's read so - Windows
  # 95's disk reads ~4x cheaper; IDE_ENABLE_READ_HANDLE, IDE_DISK_CACHE_KB: reads by a read-only handle, whose seeks
  # don't walk the image's clusters, and a cache of them: Windows 95's start read for 3 s instead of 8; IDE_WRITE_BEHIND_KB: writes wait in
  # memory, and the other CPU puts them on the card, in their order (pc_core.cpp's disk_task); JIT_ASYNC, JIT_HOT=64: a block is compiled after 64 runs, on the other CPU (pc_core.cpp's
  # recompiler_task) - Golf's first hole 0.5 s sooner than after 32, 3 s sooner than after 8: more code is slower to fetch; VGA_RETRACE_BY_CLOCK: DOS games that wait for the screen's retrace
  # see 70 a second, not one for each time the display task came by: 25 to 60; PC_SNAPSHOT, DISK_UNDO: a PC kept as
  # it is at the end of a session, and a way back for its disks: pc_keep.h)
  DEFINITIONS USE_FAST FAST_PD FAST_PD_SIZE=0x260000 PD_TENURED=0x160000 FAST_JIT JIT_CODE_SIZE=0x100000 BUILD_ESP32 BPP=16 I386_ENABLE_FPU USE_FMOPL MIXER_BUF_LEN=512 PC_STEP_COUNT=2048 PD_X87_ENABLED IDE_ENABLE_WRITE_GATHER IDE_ENABLE_READ_GATHER IDE_ENABLE_READ_HANDLE IDE_DISK_CACHE_KB=768 IDE_WRITE_BEHIND_KB=256 JIT_ASYNC JIT_HOT=64 VGA_RETRACE_BY_CLOCK PC_SNAPSHOT DISK_UNDO IRAM_ATTR_CPU_EXEC1=
              "PC_CORE_VERSION=\"${version}\""
  COMPAT
  OPTIONS $<$<COMPILE_LANGUAGE:C>:-std=gnu11> $<$<COMPILE_LANGUAGE:C>:-w>)
