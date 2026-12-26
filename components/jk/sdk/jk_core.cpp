// Star Wars: Jedi Knight (and Mysteries of the Sith) on OpenJKDF2, as an
// emulator-SDK core: the game API (../include/jk.hpp, ../src) behind
// emu::sdk::Core. The ROM is the marker file in the game's install folder
// (jk.cd, or jkmots.cd / *.jkm for MotS); the engine runs on its own tasks
// (its FreeRTOS calls on emu-sdk's compat layer), its heap is the core's
// scratch block, its touch controls are emu-sdk's touch layouts and its HUD
// the frames' overlay.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "jk.hpp"
#include "tab5-emu.hpp"

namespace sdk = emu::sdk;

namespace {

class JkCore final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    if (!game.rom_path || !*game.rom_path) {
      return sdk::Status::Unsupported;
    }
    BoxEmu::get().launch(game);
    // (the mixer asks for this rate when the engine starts: it must be the
    // firmware's too, or the sound plays at another speed)
    Tab5Emu::get().audio_sample_rate(CONFIG_JK_AUDIO_SAMPLE_RATE);
    Tab5Emu::get().set_scratch(game.scratch, game.scratch ? game.scratch_size : 0);
    const std::string rom = game.rom_path;
    const char *saves = game.size >= offsetof(sdk::LaunchInfo, save_dir) + sizeof(game.save_dir) && game.save_dir
                            ? game.save_dir
                            : "/sdcard/saves";
    jk::ensure_pool();
    if (!jk::init({.game_dir = rom.substr(0, rom.rfind('/')), .save_dir = saves, .mots = jk::is_mots_marker(rom)})) {
      jk::deinit();
      return sdk::Status::Error;
    }
    return sdk::Status::Ok;
  }

  void run() noexcept override {
    // (the engine runs on its own task: this watches for its end)
    if (!jk::run_frame() && !ended_) {
      ended_ = true;
      sdk::host::end_game();
    }
  }

  void reset() noexcept override { jk::reset(); }

  bool save_state(const char *path) noexcept override { return path && *path && jk::save(path, slot_of(path)); }

  bool load_state(const char *path) noexcept override { return path && *path && jk::load(path, slot_of(path)); }

  sdk::Frame frame() noexcept override {
    const auto [w, h] = jk::video_size();
    const auto buffer = jk::video_buffer_rgb565();
    if (!w || !h || buffer.size() < w * h * 2) {
      return {};
    }
    return {reinterpret_cast<const uint16_t *>(buffer.data()), static_cast<uint16_t>(w), static_cast<uint16_t>(h),
            static_cast<uint32_t>(w)};
  }

  void paused(bool on) noexcept override {
    if (on) {
      jk::pause();
    } else {
      jk::resume();
    }
  }

  void stop() noexcept override { jk::deinit(); }

private:
  // the firmware's save file for slot N: <saves>/<game>_<N>_jk.sav (the
  // engine names its save "Slot N")
  static int slot_of(const char *path) {
    const std::string p = path;
    const size_t end = p.rfind("_jk.sav");
    const size_t start = end == std::string::npos ? end : p.rfind('_', end - 1);
    return start == std::string::npos ? 0 : atoi(p.c_str() + start + 1);
  }

  bool ended_ = false;
};

JkCore s_core;

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "jk",
    .version = JK_CORE_VERSION,
    .save_extension = "_jk.sav",
    .display_width = 640, // (the menus'; video::display_size() follows the frames)
    .display_height = 480,
    .core = &s_core,
    .settings = nullptr,
    .setting_count = 0,
    .scratch_bytes = 6 * 1024 * 1024, // (the engine's heap: the firmware's ROM arena)
    .per_game_settings = 0,
};

} // namespace

EMU_SDK_CORE(s_info)
