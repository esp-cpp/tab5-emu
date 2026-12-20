// ScummVM as an emulator-SDK core: the backend's cart functions
// (scummvm/backends/platform/esp32/include/scummvm_port.hpp) behind
// emu::sdk::Core. The game is the folder of the ROM (a *.scummvm marker
// file); the engine and its mixer run in tasks of their own, and the backend
// shows its frames itself. The screen is a pointer (no touch gamepad). What a
// game allocates while it runs is in its arena, the core's scratch block.
#include <cstdio>
#include <string>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "scummvm_port.hpp"

namespace sdk = emu::sdk;

namespace {

// (saves are the firmware's files, whatever the slot: the backend redirects
// the engine's save and load to them)
constexpr int kSlot = 1;

class ScummvmCore final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    if (!game.rom_path || !*game.rom_path) {
      return sdk::Status::Unsupported;
    }
    BoxEmu::get().launch(game);
    // point and click: the screen is the mouse
    sdk::input::touch_pointer_only(true);
    const std::string rom = game.rom_path;
    const std::string dir = rom.substr(0, rom.rfind('/'));
    // the game's arena: the scratch block (no heap block of its own)
    scummvm_set_arena(game.scratch, game.scratch ? game.scratch_size : 0);
    if (!scummvm_start(dir)) {
      printf("scummvm: can't start the game in %s\n", dir.c_str());
      scummvm_shutdown();
      return sdk::Status::Error;
    }
    return sdk::Status::Ok;
  }

  void run() noexcept override {
    // the game quit (from its own menu) or failed: back to the launcher
    if (!scummvm_running()) {
      if (!ended_) {
        const auto status = scummvm_status();
        if (!status.empty()) {
          printf("scummvm: %s\n", status.c_str());
        }
        ended_ = true;
        sdk::host::end_game();
      }
    }
    sdk::timer::sleep_us(16000); // (the engine's task draws: this only watches it)
  }

  void reset() noexcept override {}

  // (the engine saves while parked, as for the pause menu: a save asked for
  // outside it parks it for the while)
  bool save_state(const char *path) noexcept override {
    if (!path || !*path) {
      return false;
    }
    const bool was_paused = paused_;
    if (!was_paused) {
      scummvm_pause();
    }
    const bool ok = scummvm_save(path, kSlot);
    if (!was_paused) {
      scummvm_resume();
    }
    if (!ok) {
      printf("scummvm: the game can't save now (%s)\n", path);
    }
    return ok;
  }

  bool load_state(const char *path) noexcept override { return path && *path && scummvm_load(path, kSlot); }

  sdk::Frame frame() noexcept override {
    const auto [w, h] = scummvm_video_size();
    const auto buffer = scummvm_video_buffer(); // (RGB565, a snapshot)
    if (buffer.empty() || w <= 0 || h <= 0 || buffer.size() < size_t(w) * h * 2) {
      return {};
    }
    return {reinterpret_cast<const uint16_t *>(buffer.data()), static_cast<uint16_t>(w), static_cast<uint16_t>(h),
            static_cast<uint16_t>(w)};
  }

  void paused(bool on) noexcept override {
    paused_ = on;
    if (on) {
      scummvm_pause();
    } else {
      scummvm_resume();
    }
  }

  void stop() noexcept override { scummvm_shutdown(); }

private:
  bool ended_ = false;
  bool paused_ = false;
};

ScummvmCore s_core;

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "scummvm",
    .version = SCUMMVM_CORE_VERSION,
    .save_extension = "_scummvm.sav",
    // (the DOS games' 320x200 was drawn for a 4:3 screen)
    .display_width = 320,
    .display_height = 240,
    .core = &s_core,
    .settings = nullptr,
    .setting_count = 0,
    .scratch_bytes = 8 * 1024 * 1024, // (the game's arena: Rebel Assault II, 640x400, takes ~6 MB)
    .per_game_settings = 0,
};

} // namespace

EMU_SDK_CORE(s_info)
