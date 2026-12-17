#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

void reset_gba_core();
/// The ROM is read from the file (gpSP pages large ROMs from disk)
void init_gba(const std::string &rom_path);
/// false: no such state, or the core rejected it
bool load_gba(std::string_view save_path);
/// false: the core could not serialize, or the file was not written
bool save_gba(std::string_view save_path);
void run_gba_rom();
void deinit_gba();
/// Whether init_gba() got the game going
bool gba_running();
std::span<uint8_t> get_gba_video_buffer();
#if defined(EMU_SDK_CORE_BUILD)
/// The ROM cache's arena: the core's scratch block (before init_gba)
void gba_set_arena(uint8_t *arena, size_t bytes);
#endif
