#pragma once

#include <cstdint>
#include <span>
#include <string>

/// The game: its own code, translated when it starts, on tpm-decomp's runtime.
namespace tpm::engine {

enum class Start {
  Ok,
  NoDisc,    ///< no disc image in the folder
  WrongDisc, ///< another game's, another revision's
  NoMemory,
  Error,
};

/// Open the disc image in data_dir (a .bin of raw 2352-byte sectors) and
/// start the game. memory_card: the image file of the card in port 1 (128 KB,
/// the format PC emulators use; made, formatted, the first time the game
/// looks; empty: no card). After a failed start, nothing is left running.
Start init(const std::string &data_dir, const std::string &memory_card);
void deinit();
bool running();
void pause();
void resume();
/// The last presented frame (320x240 RGB565), or empty.
std::span<uint8_t> last_frame();
/// Save states, while paused. A state loads only into the core's build that
/// wrote it, with the game's memory where it was (see release_arena).
bool save_state(const std::string &path);
bool load_state(const std::string &path);
/// The game's PSRAM block is kept from one init() to the next (save states
/// need it at the same address); free it after the last.
void release_arena();

} // namespace tpm::engine
