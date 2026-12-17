// 32X / Genesis (PicoDrive) as an emulator-SDK core: the glue
// (../port/src/sega32x.cpp, on emu-sdk's compat layer with its SDK paths)
// behind emu::sdk::Core. PicoDrive reads the ROM into the core's scratch
// block; the SH-2s run on core 0 and the rest of the console on core 1 (the
// SDK's tasks), the SH-2 recompiler's code in the SDK's code memory (1.6).
// Run-ahead (the SH-2s may run further ahead: faster, less exact timing) is
// each game's own setting (1.7).
#include <cstdio>
#include <string>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "sega32x.hpp"

namespace sdk = emu::sdk;

namespace {

constexpr uint16_t kWidth = 320, kHeight = 224;

const sdk::settings::Setting kSettings[] = {
    {.key = "run_ahead",
     .label = "32X run-ahead",
     .kind = sdk::settings::Kind::Toggle,
     .default_value = 0,
     .min = 0,
     .max = 1,
     .step = 1,
     .choices = nullptr,
     .choice_count = 0},
};

class Sega32xCore final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    if (!game.rom_path || !*game.rom_path) {
      return sdk::Status::Unsupported;
    }
    BoxEmu::get().launch(game);
    set_32x_arena(game.scratch, game.scratch ? game.scratch_size : 0);
    if (!init_32x(game.rom_path)) {
      return sdk::Status::Error;
    }
    set_32x_run_ahead(sdk::settings::value(0) != 0);
    return sdk::Status::Ok;
  }

  void run() noexcept override { run_32x_rom(); }

  void reset() noexcept override { reset_32x(); }

  bool save_state(const char *path) noexcept override { return path && *path && save_32x(path); }

  bool load_state(const char *path) noexcept override { return path && *path && load_32x(path); }

  sdk::Frame frame() noexcept override {
    const auto buffer = get_32x_video_buffer(); // (RGB565, 320 pixels a row)
    if (buffer.empty()) {
      return {};
    }
    return {reinterpret_cast<const uint16_t *>(buffer.data()), kWidth,
            static_cast<uint16_t>(buffer.size() / (kWidth * 2)), kWidth};
  }

  void paused(bool) noexcept override {} // (its tasks follow the game's frames)

  void settings_changed() noexcept override { set_32x_run_ahead(sdk::settings::value(0) != 0); }

  void stop() noexcept override { deinit_32x(); }
};

Sega32xCore s_core;

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "32x",
    .version = SEGA32X_CORE_VERSION,
    .save_extension = "_32x.sav",
    .display_width = kWidth,
    .display_height = kHeight,
    .core = &s_core,
    .settings = kSettings,
    .setting_count = 1,
    .scratch_bytes = 0,      // (the default 4 MB: the largest 32X ROM)
    .per_game_settings = 1u, // (run-ahead: some games misbehave with it)
};

} // namespace

EMU_SDK_CORE(s_info)
