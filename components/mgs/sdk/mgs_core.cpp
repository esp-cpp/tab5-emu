// Metal Gear Solid as an emulator-SDK core: the game API (../include/mgs.hpp,
// ../src) behind emu::sdk::Core. The ROM is the disc files' folder's
// STAGE.DIR (port/extract_disc.py's, in a folder called MGS); the game runs
// on its own tasks (the PSX threads, the vblank tick, the scanout, the
// mixer: the port's FreeRTOS calls on emu-sdk's compat layer), its arena (the
// PSX's RAM, VRAM, the SPU, ...) is the core's scratch block, and its memory
// card is the firmware's file for it, in the firmware's saves folder.
#include <cstdio>
#include <string>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "mgs.hpp"
#include "tab5-emu.hpp"

namespace sdk = emu::sdk;

namespace {

constexpr uint16_t kWidth = 320, kHeight = 240;

class MgsCore final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    if (!game.rom_path || !*game.rom_path) {
      return sdk::Status::Unsupported;
    }
    BoxEmu::get().launch(game);
    Tab5Emu::get().set_scratch(game.scratch, game.scratch ? game.scratch_size : 0);
    const std::string rom = game.rom_path;
    const std::string data_dir = rom.substr(0, rom.rfind('/'));
    // (as the firmware names it: <saves>/<the game's folder>_card1.mcd)
    const std::string folder = data_dir.substr(data_dir.rfind('/') + 1);
    const char *saves = game.size >= offsetof(sdk::LaunchInfo, save_dir) + sizeof(game.save_dir) && game.save_dir
                            ? game.save_dir
                            : "/sdcard/saves";
    const std::string card = std::string(saves) + "/" + folder + "_card1.mcd";
    if (!mgs::init({.data_dir = data_dir, .memory_card = card})) {
      // (what it started: stop() is not called after a failed start)
      mgs::deinit();
      mgs::release_arena();
      return sdk::Status::Error;
    }
    return sdk::Status::Ok;
  }

  void run() noexcept override {
    // (the game runs on its own tasks: this only watches for its end)
    if (!mgs::running() && !ended_) {
      ended_ = true;
      sdk::host::end_game();
    }
    sdk::timer::sleep_us(10000);
  }

  void reset() noexcept override {
    if (!mgs::reset() && !ended_) {
      printf("mgs: could not restart the game\n");
      ended_ = true;
      sdk::host::end_game();
    }
  }

  bool save_state(const char *path) noexcept override { return path && *path && mgs::save_state(path); }

  bool load_state(const char *path) noexcept override { return path && *path && mgs::load_state(path); }

  const char *state_error() noexcept override { return mgs::state_error(); }

  sdk::Frame frame() noexcept override {
    const auto buffer = mgs::video_buffer_rgb565();
    if (buffer.size() < size_t{kWidth} * kHeight * 2) {
      return {};
    }
    return {reinterpret_cast<const uint16_t *>(buffer.data()), kWidth, kHeight, kWidth};
  }

  void paused(bool on) noexcept override {
    if (on) {
      mgs::pause();
    } else {
      mgs::resume();
    }
  }

  void stop() noexcept override {
    mgs::deinit();
    mgs::release_arena(); // (the scratch block: the firmware takes it back)
  }

private:
  bool ended_ = false;
};

MgsCore s_core;

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "mgs",
    .version = MGS_CORE_VERSION,
    .save_extension = "_mgs.sav",
    .display_width = kWidth,
    .display_height = kHeight,
    .core = &s_core,
    .settings = nullptr,
    .setting_count = 0,
    .scratch_bytes = 6 * 1024 * 1024, // (the game's arena: ~3.8 MB)
    .per_game_settings = 0,
};

} // namespace

EMU_SDK_CORE(s_info)
