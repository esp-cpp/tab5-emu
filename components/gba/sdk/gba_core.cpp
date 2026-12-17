// GBA (gpSP) as an emulator-SDK core: the glue (../src/gba.cpp, a libretro
// host, on emu-sdk's compat layer with its SDK paths) behind emu::sdk::Core.
// gpSP pages the ROM from the card itself, into a cache whose arena is the
// core's scratch block (CoreInfo::scratch_bytes asks for 6 MB; more 1 MB
// blocks come from the heap while there is room). On the ESP32-P4 the RISC-V
// recompiler runs its code from the SDK's code memory (SDK 1.6).
#include <cstdio>
#include <string>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "gba.hpp"

namespace sdk = emu::sdk;

namespace {

constexpr uint16_t kWidth = 240, kHeight = 160;

class GbaCore final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    if (!game.rom_path || !*game.rom_path) {
      return sdk::Status::Unsupported;
    }
    BoxEmu::get().launch(game);
    gba_set_arena(game.scratch, game.scratch ? game.scratch_size : 0);
    init_gba(game.rom_path);
    if (!gba_running()) {
      return sdk::Status::Error;
    }
    return sdk::Status::Ok;
  }

  void run() noexcept override { run_gba_rom(); }

  void reset() noexcept override { reset_gba_core(); }

  bool save_state(const char *path) noexcept override { return path && *path && save_gba(path); }

  bool load_state(const char *path) noexcept override { return path && *path && load_gba(path); }

  sdk::Frame frame() noexcept override {
    const auto buffer = get_gba_video_buffer(); // (RGB565, the last frame pushed)
    if (buffer.empty()) {
      return {};
    }
    return {reinterpret_cast<const uint16_t *>(buffer.data()), kWidth, kHeight, kWidth};
  }

  void paused(bool) noexcept override {} // (one task: the game's)

  void stop() noexcept override { deinit_gba(); }
};

GbaCore s_core;

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "gba",
    .version = GBA_CORE_VERSION,
    .save_extension = "_gba.sav",
    .display_width = kWidth,
    .display_height = kHeight,
    .core = &s_core,
    .settings = nullptr,
    .setting_count = 0,
    .scratch_bytes = 6 * 1024 * 1024,
};

} // namespace

EMU_SDK_CORE(s_info)
