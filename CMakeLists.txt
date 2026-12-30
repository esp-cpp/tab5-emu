# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.20)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

set(EXTRA_COMPONENT_DIRS
  "components"
)

add_compile_definitions(BOARD_HAS_PSRAM)

# ESP-IDF 6.1 added fields to some esp_lcd callback structs; the espp BSP from
# the component registry designated-initializes them and would otherwise fail
# under -Werror=missing-field-initializers.
idf_build_set_property(COMPILE_OPTIONS "-Wno-error=missing-field-initializers" APPEND)

### Jedi Knight: Dark Forces II and Mysteries of the Sith (OpenJKDF2):
### jk.core, from components/jk/sdk ###
set(JK_SDK_CORE ON)
set(JK_COMPONENTS "jk") # (its Kconfig only)
### Sega 32X (PicoDrive): 32x.core, from components/picodrive/sdk (the SH-2
### recompiler included) ###
set(SEGA32X_SDK_CORE ON)
### SNES (snes9x2005): snes.core, from components/snes/sdk (the SuperFX
### recompiler included) ###
set(SNES_SDK_CORE ON)
### GBA (gpSP): gba.core, from components/gba/sdk (the RISC-V recompiler
### included) ###
set(GBA_SDK_CORE ON)
### Metal Gear Solid (mgs_reversing decompilation on psyz, native, shared with
### esp-box-emu): mgs.core, from components/mgs/mgs_reversing/sdk ###
set(MGS_SDK_CORE ON)
### Star Wars Episode I: The Phantom Menace (tpm-decomp on psyz, native, shared
### with esp-box-emu): tpm.core, from components/tpm/tpm-decomp/sdk (it translates
### Sony's libraries from the player's own disc image when it starts) ###
set(TPM_SDK_CORE ON)
set(TPM_COMPONENTS tpm) # (its Kconfig only)
### PICO-8 (femto8, shared with esp-box-emu): pico8.core, from
### components/pico8/femto8/sdk ###
set(PICO8_SDK_CORE ON)
### Quake (esp-cpp/quakegeneric: WinQuake, software rendered): quake.core,
### from components/quake/sdk ###
set(QUAKE_SDK_CORE ON)
### A PC (hchunhui/tiny386: an i386 PC, Windows 95 and its games): pc.core,
### from components/pc/sdk ###
set(PC_SDK_CORE ON)

### Cores shared with esp-box-emu (each core + its port/ glue a submodule) ###
### NES (nofrendo): an emulator-SDK core file, nes.core, which the build
### makes from components/nes/nofrendo/sdk and ships with its other core
### files (see the SDK cores below, components/emu-sdk, main/sdk_cart.hpp) ###
set(NES_SDK_CORE ON)
### Genesis / Mega Drive (gwenesis): likewise genesis.core, from
### components/genesis/gwenesis/sdk ###
set(GENESIS_SDK_CORE ON)
### Game Boy / Color (gnuboy): likewise gb.core and gbc.core, from
### components/gbc/gnuboy/sdk ###
set(GBC_SDK_CORE ON)
### Master System / Game Gear (SMS Plus): likewise sms.core and gg.core, from
### components/sms/smsplus/sdk ###
set(SMS_SDK_CORE ON)
### MSX (fMSX): likewise msx.core, from components/msx/fmsx/sdk ###
set(MSX_SDK_CORE ON)
### Doom (PrBoom): likewise doom.core, from components/doom/prboom/sdk ###
set(DOOM_SDK_CORE ON)
### Dark Forces (The Force Engine): likewise darkforces.core, from
### components/darkforces/TheForceEngine/sdk ###
set(DARKFORCES_SDK_CORE ON)
### ScummVM (esp-cpp/scummvm: Star Trek: 25th Anniversary / Judgment Rites):
### scummvm.core, from components/scummvm/sdk ###
set(SCUMMVM_SDK_CORE ON)

if(JK_COMPONENTS)
  add_compile_definitions(ENABLE_JK)
endif()
if(GENESIS_SDK_CORE)
  add_compile_definitions(ENABLE_GENESIS)
endif()
if(SEGA32X_SDK_CORE)
  add_compile_definitions(ENABLE_32X)
endif()
if(SNES_SDK_CORE)
  add_compile_definitions(ENABLE_SNES)
endif()
if(GBA_SDK_CORE)
  add_compile_definitions(ENABLE_GBA)
endif()
if(MGS_SDK_CORE)
  add_compile_definitions(ENABLE_MGS)
endif()
if(TPM_COMPONENTS)
  add_compile_definitions(ENABLE_TPM)
endif()
if(PICO8_SDK_CORE)
  add_compile_definitions(ENABLE_PICO8)
endif()

if(NES_SDK_CORE)
  add_compile_definitions(ENABLE_NES)
endif()
if(GBC_SDK_CORE)
  add_compile_definitions(ENABLE_GBC)
endif()
if(SMS_SDK_CORE)
  add_compile_definitions(ENABLE_SMS)
endif()
if(MSX_SDK_CORE)
  add_compile_definitions(ENABLE_MSX)
endif()
if(DOOM_SDK_CORE)
  add_compile_definitions(ENABLE_DOOM)
endif()
if(DARKFORCES_SDK_CORE)
  add_compile_definitions(ENABLE_DARKFORCES)
endif()
if(SCUMMVM_SDK_CORE)
  add_compile_definitions(ENABLE_SCUMMVM)
endif()
if(QUAKE_SDK_CORE)
  add_compile_definitions(ENABLE_QUAKE)
endif()
if(PC_SDK_CORE)
  add_compile_definitions(ENABLE_PC)
endif()

set(GAME_COMPONENTS
  ${JK_COMPONENTS}
  ${TPM_COMPONENTS}
  )

set(
  COMPONENTS
  main esptool_py esp_lcd esp_psram task format display display_drivers monitor timer
  ${GAME_COMPONENTS} tab5-emu pool_allocator shared_memory gui menu rom_info statistics settings emulink emu-sdk
  CACHE STRING
  "List of components to include"
  FORCE
  )

# the USB link (components/emulink) builds against this board, and serves the
# OTA service itself: the partition table has two emulator slots
# (partitions.csv), so an update writes the other one while the emulator runs
idf_build_set_property(EMULINK_BOARD_COMPONENT tab5-emu)
idf_build_set_property(EMULINK_OTA ON)

project(tab5-emu)

set(CMAKE_CXX_STANDARD 23)

# The emulator-SDK cores this firmware ships (the *_SDK_CORE above), built with
# it (components/emu-sdk/cmake/emu_host.cmake). Their files go to the card
# (tools/post_link.py --sdk-core); the
# link learns their sizes (main/carts.hpp) and CRCs (so the ELF, which names
# the core folder, changes whenever a core does: the hosts skip files already
# there at their size)
set(sdk_core_args)
set(sdk_cores)
if(NES_SDK_CORE)
  list(APPEND sdk_cores nes ${CMAKE_CURRENT_LIST_DIR}/components/nes/nofrendo/sdk)
endif()
if(GENESIS_SDK_CORE)
  list(APPEND sdk_cores genesis ${CMAKE_CURRENT_LIST_DIR}/components/genesis/gwenesis/sdk)
endif()
if(GBC_SDK_CORE)
  list(APPEND sdk_cores gb,gbc ${CMAKE_CURRENT_LIST_DIR}/components/gbc/gnuboy/sdk)
endif()
if(SMS_SDK_CORE)
  list(APPEND sdk_cores sms,gg ${CMAKE_CURRENT_LIST_DIR}/components/sms/smsplus/sdk)
endif()
if(MSX_SDK_CORE)
  list(APPEND sdk_cores msx ${CMAKE_CURRENT_LIST_DIR}/components/msx/fmsx/sdk)
endif()
if(DOOM_SDK_CORE)
  list(APPEND sdk_cores doom ${CMAKE_CURRENT_LIST_DIR}/components/doom/prboom/sdk)
endif()
if(PICO8_SDK_CORE)
  list(APPEND sdk_cores pico8 ${CMAKE_CURRENT_LIST_DIR}/components/pico8/femto8/sdk)
endif()
if(DARKFORCES_SDK_CORE)
  list(APPEND sdk_cores darkforces ${CMAKE_CURRENT_LIST_DIR}/components/darkforces/TheForceEngine/sdk)
endif()
if(GBA_SDK_CORE)
  list(APPEND sdk_cores gba ${CMAKE_CURRENT_LIST_DIR}/components/gba/sdk)
endif()
if(SNES_SDK_CORE)
  list(APPEND sdk_cores snes ${CMAKE_CURRENT_LIST_DIR}/components/snes/sdk)
endif()
if(SEGA32X_SDK_CORE)
  list(APPEND sdk_cores 32x ${CMAKE_CURRENT_LIST_DIR}/components/picodrive/sdk)
endif()
if(SCUMMVM_SDK_CORE)
  list(APPEND sdk_cores scummvm ${CMAKE_CURRENT_LIST_DIR}/components/scummvm/sdk)
endif()
if(JK_SDK_CORE)
  # (the menuconfig choices: components/jk/Kconfig's CONFIG_JK_*, the core
  # project's settings of the same names less CONFIG_)
  set(EMU_SDK_CORE_ARGS_jk)
  foreach(v ENGINE INTERNAL_WIDTH INTERNAL_HEIGHT MENU_WIDTH MENU_HEIGHT AUDIO_SAMPLE_RATE SITHAI_MAX_ACTORS
          FS_DIR_CACHE_ENTRIES MATERIAL_PURGE_FREE_KB MATERIAL_PURGE_AGE_FRAMES ENGINE_ARGS)
    set(x "${CONFIG_JK_${v}}")
    if(x STREQUAL "y")
      set(x 1)
    elseif(x STREQUAL "" AND NOT v STREQUAL "ENGINE_ARGS")
      set(x 0) # (an option whose dependency is off)
    endif()
    list(APPEND EMU_SDK_CORE_ARGS_jk "-DJK_${v}=${x}")
  endforeach()
  list(APPEND sdk_cores jk ${CMAKE_CURRENT_LIST_DIR}/components/jk/sdk)
endif()
if(TPM_SDK_CORE)
  # (the menuconfig choices: components/tpm/Kconfig's CONFIG_TPM_*, the core
  # project's settings of the same names less CONFIG_)
  set(EMU_SDK_CORE_ARGS_tpm)
  foreach(v GPU_BENCH_FILE MOVIES GPU_WORKERS PPA_FILL FRAMESKIP
          TEST_STATE TEST_PAUSE_VBLANK AUTOPRESS SERIAL_SCREENSHOT_SECONDS SERIAL_FULL_SHOT_VBLANK
          GPU_TRACE_VBLANK PROFILE_VBLANK BENCH_FROM BENCH_TO)
    set(x "${CONFIG_TPM_${v}}")
    if(v MATCHES "_FILE$")
      if(x AND NOT IS_ABSOLUTE "${x}")
        set(x "${CMAKE_CURRENT_LIST_DIR}/${x}")
      endif()
    elseif(x STREQUAL "y")
      set(x 1)
    elseif(x STREQUAL "" AND NOT v MATCHES "^(TEST_STATE|AUTOPRESS)$")
      set(x 0) # (an option whose dependency is off)
    endif()
    list(APPEND EMU_SDK_CORE_ARGS_tpm "-DTPM_${v}=${x}")
  endforeach()
  # (Metal Gear Solid's psyz, and what its core has for the picture and the board)
  list(APPEND EMU_SDK_CORE_ARGS_tpm "-DTPM_PSYZ=${CMAKE_CURRENT_LIST_DIR}/components/mgs/psyz"
       "-DMGS_SDK=${CMAKE_CURRENT_LIST_DIR}/components/mgs/mgs_reversing/sdk")
  list(APPEND sdk_cores tpm ${CMAKE_CURRENT_LIST_DIR}/components/tpm/tpm-decomp/sdk)
endif()
if(MGS_SDK_CORE)
  list(APPEND sdk_cores mgs ${CMAKE_CURRENT_LIST_DIR}/components/mgs/mgs_reversing/sdk)
endif()
if(QUAKE_SDK_CORE)
  list(APPEND sdk_cores quake ${CMAKE_CURRENT_LIST_DIR}/components/quake/sdk)
endif()
if(PC_SDK_CORE)
  list(APPEND sdk_cores pc ${CMAKE_CURRENT_LIST_DIR}/components/pc/sdk)
endif()
if(sdk_cores)
  include(${CMAKE_CURRENT_LIST_DIR}/components/emu-sdk/cmake/emu_host.cmake)
  emu_sdk_ship_cores(OUTPUT sdk_core_files CORES ${sdk_cores})
  list(TRANSFORM sdk_core_files PREPEND "--sdk-core=" OUTPUT_VARIABLE sdk_core_args)
endif()

# Executing from flash, .ext_ram.data (components/tab5-emu/ext_ram_data.ld)
# is PSRAM, which the image cannot hold: after linking, its bytes go into the
# flash array tab5_ext_ram_data_image and the section becomes NOBITS, before
# the .bin is made from the ELF
if(NOT CONFIG_SPIRAM_XIP_FROM_PSRAM)
  idf_build_get_property(python PYTHON)
  add_custom_command(TARGET ${CMAKE_PROJECT_NAME}.elf POST_BUILD
    COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/tools/ext_ram_data_image.py $<TARGET_FILE:${CMAKE_PROJECT_NAME}.elf>
    # likewise the code that runs from PSRAM (components/tab5-emu/psram_code.ld);
    # and the SDK core files go to build/cores, with cores.json (emulink ota
    # copies them to the card). (Last: cores.json names the SHA-256 of the ELF
    # as it leaves this step.)
    COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/tools/post_link.py $<TARGET_FILE:${CMAKE_PROJECT_NAME}.elf>
            --cores=${CMAKE_BINARY_DIR}/cores ${sdk_core_args}
    COMMENT "Storing .ext_ram.data in flash, writing the core files"
    VERBATIM)
endif()

# Executing from flash, LVGL and the GUI (they draw in software: from flash
# the launcher redraws visibly) run from PSRAM instead: their code and
# read-only data go to .tab5_res (tools/bss_to_psram.py --psram-code,
# components/tab5-emu/psram_code.ld), filled from flash at boot. Done on the
# archives just before the link (a POST_BUILD step can only be added in the
# component's own directory, and LVGL is a managed component); renaming an
# archive whose sections are renamed already does nothing.
if(NOT CONFIG_SPIRAM_XIP_FROM_PSRAM)
  foreach(component lvgl__lvgl emu-ui gui menu)
    idf_component_get_property(lib ${component} COMPONENT_LIB)
    add_custom_command(TARGET ${CMAKE_PROJECT_NAME}.elf PRE_LINK
      COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/tools/bss_to_psram.py
              ${CMAKE_OBJDUMP} ${CMAKE_OBJCOPY} $<TARGET_FILE:${lib}> --no-bss --psram-code
      COMMENT "Moving ${component}'s code to PSRAM"
      VERBATIM)
  endforeach()
endif()

# No updater app to flash: an update goes to the emulator's other slot (see
# partitions.csv). updater/ is the app that Tabs on the older layout (a 1 MB
# updater in ota_1) still have and update through.

# idf.py app-flash writes the app to ota_0, but after an update over USB the
# device may boot ota_1: app-flash also writes the blank OTA data (as flash
# does), so the app just written is the one that boots.
partition_table_get_partition_info(otadata_offset "--partition-type data --partition-subtype ota" "offset")
if(otadata_offset AND TARGET app-flash AND TARGET blank_ota_data)
  esptool_py_flash_target_image(app-flash otadata "${otadata_offset}" "${CMAKE_BINARY_DIR}/ota_data_initial.bin")
  add_dependencies(app-flash blank_ota_data)
endif()
