# Star Wars: Jedi Knight - Dark Forces II and Mysteries of the Sith
# (OpenJKDF2, ../OpenJKDF2) as an emulator-SDK core: jk.core, for the
# game files on the card (the player's own install).
#
#   cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> -DEMU_SDK_ESPP_DIR=<espp> \
#         -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
#   cmake --build build-sdk        # -> build-sdk/jk.core
#
# The settings are ../Kconfig's, by the same names less CONFIG_ (the firmware's
# build passes its menuconfig's: ../../../CMakeLists.txt).
cmake_minimum_required(VERSION 3.20)
project(jk-core C CXX ASM)

if(NOT EMU_SDK_DIR)
  message(FATAL_ERROR "-DEMU_SDK_DIR=<the emu-sdk checkout>")
endif()
include("${EMU_SDK_DIR}/cmake/emu_core.cmake")

set(J "${CMAKE_CURRENT_LIST_DIR}/..")
set(JK_ROOT ${J}/OpenJKDF2)
set(JK_SRC ${JK_ROOT}/src)

set(jk_numbers ENGINE=1 INTERNAL_WIDTH=426 INTERNAL_HEIGHT=240 MENU_WIDTH=640 MENU_HEIGHT=480 AUDIO_SAMPLE_RATE=22050
               SITHAI_MAX_ACTORS=256 FS_DIR_CACHE_ENTRIES=512 MATERIAL_PURGE_FREE_KB=2560
               MATERIAL_PURGE_AGE_FRAMES=900)
set(config_defs)
foreach(nv ${jk_numbers})
  string(REPLACE "=" ";" nv "${nv}")
  list(GET nv 0 n)
  list(GET nv 1 v)
  set(JK_${n} ${v} CACHE STRING "")
  list(APPEND config_defs "CONFIG_JK_${n}=${JK_${n}}")
endforeach()
set(JK_ENGINE_ARGS "" CACHE STRING "extra engine command-line arguments")
list(APPEND config_defs "CONFIG_JK_ENGINE_ARGS=\"${JK_ENGINE_ARGS}\"")

set(glue "${J}/src/jk.cpp" "${J}/src/jk_music.cpp" "${J}/third_party/stb_vorbis.c")
set(engine)
set(engine_defs)
set(engine_dirs)
if(JK_ENGINE)
  file(GLOB engine
    ${JK_SRC}/*.c
    ${JK_SRC}/*/*.c
    ${JK_SRC}/General/*.cpp
    ${JK_SRC}/Platform/Common/*.c
    ${JK_SRC}/Platform/Common/*.cpp
    ${JK_SRC}/Platform/Networking/None/*.c
    ${JK_SRC}/Platform/Posix/*.c
    ${JK_SRC}/external/fcaseopen/*.c
    ${JK_SRC}/external/libsmacker/*.c
    ${JK_SRC}/external/libsmusher/src/smush.c
    ${JK_SRC}/external/libsmusher/src/codec47.c
    ${JK_SRC}/external/libsmusher/src/codec48.c)
  file(GLOB exclude
    ${JK_SRC}/main.c
    ${JK_SRC}/hook.c
    ${JK_SRC}/Tests/*.c
    ${JK_SRC}/Dw/*.c
    ${JK_SRC}/Gui/jkGUIMultiplayer.c
    ${JK_SRC}/Gui/jkGUIBuildMulti.c)
  list(REMOVE_ITEM engine ${exclude})
  file(GLOB platform ${JK_SRC}/Platform/ESP32/*.c)
  list(APPEND engine ${platform} ${J}/generated/globals.c)
  set(engine_dirs ${JK_SRC} ${JK_SRC}/external/libsmacker ${JK_SRC}/external/libsmusher/src
      ${JK_ROOT}/3rdparty/json/include ${J}/generated ${JK_SRC}/Platform/ESP32)
  # (as ../CMakeLists.txt builds it)
  set(engine_defs PLAT_MISSING_WIN32 PLATFORM_POSIX NO_JK_MMAP LINUX_TMP PLATFORM_NOSOCKETS STDSOUND_ESP32
      TARGET_ESP32 TARGET_RETRO_HOMEBREW _XOPEN_SOURCE=500 _DEFAULT_SOURCE SMK_FAST QOL_IMPROVEMENTS
      TARGET_NO_MULTIPLAYER_MENUS OPENJKDF2_PROJECT_NAME=OpenJKDF2 OPENJKDF2_PROJECT_VERSION=0.9.9
      OPENJKDF2_MAJOR_VERSION=0 OPENJKDF2_MINOR_VERSION=9 OPENJKDF2_PATCH_VERSION=9 OPENJKDF2_TWEAK_VERSION=0
      "OPENJKDF2_RELEASE_VERSION_STRING=\"v0.9.9-esp32\"" "OPENJKDF2_RELEASE_VERSION_STRING_U=u\"v0.9.9-esp32\""
      "OPENJKDF2_RELEASE_COMMIT=\"esp32\"" "OPENJKDF2_RELEASE_COMMIT_SHORT=\"esp32\""
      "OPENJKDF2_RELEASE_COMMIT_U=u\"esp32\"" "OPENJKDF2_RELEASE_COMMIT_SHORT_U=u\"esp32\""
      SITHAI_MAX_ACTORS=${JK_SITHAI_MAX_ACTORS} JK_ESP_FS_DIRCACHE=${JK_FS_DIR_CACHE_ENTRIES}
      JK_ESP_MATERIAL_PURGE_FREE_KB=${JK_MATERIAL_PURGE_FREE_KB}
      JK_ESP_MATERIAL_PURGE_AGE=${JK_MATERIAL_PURGE_AGE_FRAMES})
  set(common -Wno-error -Wno-unused-variable -Wno-unused-function -Wno-parentheses -Wno-missing-braces
      -Wno-format -Wno-sign-compare -Wno-implicit-fallthrough -Wno-misleading-indentation -Wno-char-subscripts
      -Wno-unused-but-set-variable -Wno-int-in-bool-context -fshort-wchar -fno-fast-math
      -fno-unsafe-math-optimizations -ffp-contract=off -include ${JK_SRC}/Platform/ESP32/jk_esp_fs.h)
  set(c_srcs ${engine})
  list(FILTER c_srcs EXCLUDE REGEX "\\.cpp$")
  set(cxx_srcs ${engine})
  list(FILTER cxx_srcs INCLUDE REGEX "\\.cpp$")
  string(REPLACE ";" "\;" common_list "${common}")
  set_source_files_properties(${c_srcs} PROPERTIES COMPILE_OPTIONS
    "${common};-std=gnu11;-Wno-incompatible-pointer-types;-Wno-discarded-qualifiers;-Wno-pointer-sign;-Wno-int-conversion;-Wno-implicit-function-declaration;-Wno-return-type")
  if(cxx_srcs)
    set_source_files_properties(${cxx_srcs} PROPERTIES COMPILE_OPTIONS "${common};-std=gnu++17")
  endif()
  set_property(SOURCE ${engine} APPEND PROPERTY COMPILE_DEFINITIONS ${engine_defs})
  set_property(SOURCE ${engine} APPEND PROPERTY INCLUDE_DIRECTORIES ${engine_dirs})
  # (the glue reaches into the engine too)
  set_property(SOURCE ${glue} APPEND PROPERTY INCLUDE_DIRECTORIES ${engine_dirs})
  set_property(SOURCE ${glue} APPEND PROPERTY COMPILE_DEFINITIONS ${engine_defs})
endif()
set_source_files_properties(${J}/third_party/stb_vorbis.c PROPERTIES COMPILE_OPTIONS
  "-w;-DSTB_VORBIS_NO_PUSHDATA_API;-DSTB_VORBIS_MAX_CHANNELS=2")
set_property(SOURCE ${J}/src/jk_music.cpp APPEND PROPERTY COMPILE_DEFINITIONS
             STB_VORBIS_NO_PUSHDATA_API STB_VORBIS_MAX_CHANNELS=2)

execute_process(COMMAND git describe --always --dirty --tags WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)

emu_sdk_add_core(jk
  VERSION "${version}"
  COMPAT
  ESPP logger task
  SOURCES ${engine} ${glue} "${CMAKE_CURRENT_LIST_DIR}/jk_core.cpp"
  INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include" "${J}/include" "${J}/src" "${J}/third_party"
  DEFINITIONS ${config_defs} "JK_CORE_VERSION=\"${version}\""
  OPTIONS $<$<COMPILE_LANGUAGE:CXX>:-Wno-error>)
