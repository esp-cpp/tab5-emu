// The Phantom Menace as an emulator-SDK core: the game (../src/tpm_engine.hpp)
// behind emu::sdk::Core. The ROM is a file in the game's folder, where its
// disc image is; the game runs on its own tasks (the port's FreeRTOS calls on
// emu-sdk's compat layer), its arena is the core's scratch block, and its
// memory card is the firmware's file for it, in the firmware's saves folder.
#include <cstdio>
#include <string>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "tab5-emu.hpp"
#include "tpm_engine.hpp"

namespace sdk = emu::sdk;
namespace engine = tpm::engine;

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
    data_dir_ = rom.substr(0, rom.rfind('/'));
    // (as the firmware names it: <saves>/<the game's folder>_card1.mcd)
    const std::string folder = data_dir_.substr(data_dir_.rfind('/') + 1);
    const char *saves = game.size >= offsetof(sdk::LaunchInfo, save_dir) + sizeof(game.save_dir) && game.save_dir
                            ? game.save_dir
                            : "/sdcard/saves";
    memory_card_ = std::string(saves) + "/" + folder + "_card1.mcd";
    const engine::Start started = engine::init(data_dir_, memory_card_);
    if (started != engine::Start::Ok) {
      engine::release_arena(); // (stop() is not called after a failed start)
    }
    switch (started) {
    case engine::Start::Ok:
      return sdk::Status::Ok;
    case engine::Start::NoDisc:
      return sdk::Status::NotFound;
    case engine::Start::WrongDisc:
      return sdk::Status::Unsupported;
    case engine::Start::NoMemory:
      return sdk::Status::NoMemory;
    default:
      return sdk::Status::Error;
    }
  }

  void run() noexcept override {
    // (the game runs on its own tasks: this watches for its end)
    if (!engine::running() && !ended_) {
      ended_ = true;
      sdk::host::end_game();
    }
    sdk::timer::sleep_us(16000);
  }

  void reset() noexcept override {
    engine::deinit();
    if (engine::init(data_dir_, memory_card_) != engine::Start::Ok && !ended_) {
      printf("tpm: could not restart the game\n");
      ended_ = true;
      sdk::host::end_game();
    }
  }

  bool save_state(const char *path) noexcept override { return path && *path && engine::save_state(path); }

  bool load_state(const char *path) noexcept override { return path && *path && engine::load_state(path); }

  sdk::Frame frame() noexcept override {
    const auto buffer = engine::last_frame();
    if (buffer.size() < size_t{kWidth} * kHeight * 2) {
      return {};
    }
    return {reinterpret_cast<const uint16_t *>(buffer.data()), kWidth, kHeight, kWidth};
  }

  void paused(bool on) noexcept override {
    if (on) {
      engine::pause();
    } else {
      engine::resume();
    }
  }

  void stop() noexcept override {
    engine::deinit();
    engine::release_arena(); // (the scratch block: the firmware takes it back)
  }

private:
  std::string data_dir_, memory_card_;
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
