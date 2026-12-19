// The ESP-IDF memory attributes Espressif's Quake port put on the engine's
// arrays, for the core build: its statics are PSRAM anyway (EXT_RAM_BSS_ATTR:
// nothing to move); internal RAM is the SDK's fast data
#pragma once
#include "emu/fast.h"
#define EXT_RAM_BSS_ATTR
#define DRAM_ATTR EMU_SDK_FAST_DATA
#define IRAM_ATTR
