#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

/// Start the core on a 32X (or Mega Drive) cartridge file; false if it can't
bool init_32x(const std::string &rom_path);
void reset_32x();
/// Emulate and present one frame, paced to the console's frame rate
void run_32x_rom();
bool load_32x(std::string_view save_path);
bool save_32x(std::string_view save_path);
void deinit_32x();
/// Frames emulated since the game started
uint32_t frames_32x();
/// The last presented frame (RGB565, 320 pixels per row)
std::span<uint8_t> get_32x_video_buffer();
/// Let the SH-2s run further ahead of the 68000 (faster, timing less exact;
/// see pd_par_set_ahead); takes effect right away
void set_32x_run_ahead(bool on);
/// Whether init_32x() got the game going
bool running_32x();
#if defined(EMU_SDK_CORE_BUILD)
/// The ROM's arena: the core's scratch block (before init_32x)
void set_32x_arena(uint8_t *arena, size_t bytes);
#endif
