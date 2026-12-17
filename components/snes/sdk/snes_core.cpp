// SNES (snes9x2005) as an emulator-SDK core: the glue (../src/snes.cpp, on
// emu-sdk's compat layer with its SDK paths) behind emu::sdk::Core. The glue
// reads the ROM into the core's scratch block (CoreInfo::scratch_bytes asks
// for the largest snes9x ROM, as the firmware's ROM arena is), runs the APU
// on core 1 and draws on both cores (the SDK's tasks), and recompiles
// SuperFX blocks into the SDK's code memory (1.6).
#include <cstdio>
#include <string>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "snes.hpp"

namespace sdk = emu::sdk;

namespace {

constexpr uint16_t kWidth = 256, kHeight = 224;
// snes9x's MAX_ROM_SIZE, its header and slack (the firmware's ROM arena)
constexpr uint32_t kRomBytes = 0x600000 + 0x200 + 0x8000;

class SnesCore final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    if (!game.rom_path || !*game.rom_path) {
      return sdk::Status::Unsupported;
    }
    BoxEmu::get().launch(game);
    snes_set_arena(game.scratch, game.scratch ? game.scratch_size : 0);
    init_snes(std::string(game.rom_path));
    return snes_running() ? sdk::Status::Ok : sdk::Status::Error;
  }

  void run() noexcept override { run_snes_rom(); }

  void reset() noexcept override { reset_snes(); }

  bool save_state(const char *path) noexcept override { return path && *path && save_snes(path); }

  bool load_state(const char *path) noexcept override { return path && *path && load_snes(path); }

  sdk::Frame frame() noexcept override {
    // (packed RGB565; the size may change: a game's hi-res or interlaced modes)
    const auto buffer = get_snes_video_buffer();
    const auto [w, h] = get_snes_video_size();
    if (buffer.empty()) {
      return {};
    }
    return {reinterpret_cast<const uint16_t *>(buffer.data()), static_cast<uint16_t>(w), static_cast<uint16_t>(h),
            static_cast<uint32_t>(w)};
  }

  void paused(bool) noexcept override {} // (the APU and drawing tasks follow the game's frames)

  void stop() noexcept override { deinit_snes(); }
};

SnesCore s_core;

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "snes",
    .version = SNES_CORE_VERSION,
    .save_extension = "_snes.sav",
    .display_width = kWidth,
    .display_height = kHeight,
    .core = &s_core,
    .settings = nullptr,
    .setting_count = 0,
    .scratch_bytes = kRomBytes,
};

} // namespace

EMU_SDK_CORE(s_info)
