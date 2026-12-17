// The Phantom Menace as an emulator-SDK core: the game API (../include/tpm.hpp,
// ../src) behind emu::sdk::Core. The ROM is a file in the game's folder (its
// disc image, or the data viewer's); the recompiled game runs on its own
// tasks (the port's FreeRTOS calls on emu-sdk's compat layer), its arena is
// the core's scratch block, and its memory card is the firmware's file for
// it, in the firmware's saves folder.
#include <cstdio>
#include <string>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "tab5-emu.hpp"
#include "tpm.hpp"

namespace sdk = emu::sdk;

namespace {

constexpr uint16_t kWidth = 320, kHeight = 240;

class TpmCore final : public sdk::Core {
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
    if (!tpm::init({.data_dir = data_dir, .memory_card = std::string(saves) + "/" + folder + "_card1.mcd"})) {
      // (what it started: stop() is not called after a failed start)
      tpm::deinit();
      tpm::release_arena();
      return sdk::Status::Error;
    }
    return sdk::Status::Ok;
  }

  void run() noexcept override {
    // (the game runs on its own tasks: this keeps its slides going and
    // watches for its end)
    if (!tpm::update() && !ended_) {
      ended_ = true;
      sdk::host::end_game();
    }
    sdk::timer::sleep_us(16000);
  }

  void reset() noexcept override {
    if (!tpm::reset() && !ended_) {
      printf("tpm: could not restart the game\n");
      ended_ = true;
      sdk::host::end_game();
    }
  }

  bool save_state(const char *path) noexcept override { return path && *path && tpm::save_state(path); }

  bool load_state(const char *path) noexcept override { return path && *path && tpm::load_state(path); }

  sdk::Frame frame() noexcept override {
    const auto buffer = tpm::video_buffer_rgb565();
    if (buffer.size() < size_t{kWidth} * kHeight * 2) {
      return {};
    }
    return {reinterpret_cast<const uint16_t *>(buffer.data()), kWidth, kHeight, kWidth};
  }

  void paused(bool on) noexcept override {
    if (on) {
      tpm::pause();
    } else {
      tpm::resume();
    }
  }

  void stop() noexcept override {
    tpm::deinit();
    tpm::release_arena(); // (the scratch block: the firmware takes it back)
  }

private:
  bool ended_ = false;
};

TpmCore s_core;

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "tpm",
    .version = TPM_CORE_VERSION,
    .save_extension = "_tpm.sav",
    .display_width = kWidth,
    .display_height = kHeight,
    .core = &s_core,
    .settings = nullptr,
    .setting_count = 0,
    .scratch_bytes = 6 * 1024 * 1024, // (the game's arena: ~5 MB)
    .per_game_settings = 0,
};

} // namespace

EMU_SDK_CORE(s_info)
