#pragma once

#include <algorithm>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <utility>
#include <vector>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"


#include "sdk_cart.hpp"
#include "sdk_settings.hpp"

// The sizes of the emulator-SDK core files this firmware ships (absolute
// symbols from the link: emu-sdk's emu_sdk_ship_cores)
extern "C" const char emu_sdk_core_size_nes[];
extern "C" const char emu_sdk_core_size_genesis[];
extern "C" const char emu_sdk_core_size_gb[];
extern "C" const char emu_sdk_core_size_gbc[];
extern "C" const char emu_sdk_core_size_sms[];
extern "C" const char emu_sdk_core_size_gg[];
extern "C" const char emu_sdk_core_size_msx[];
extern "C" const char emu_sdk_core_size_doom[];
extern "C" const char emu_sdk_core_size_pico8[];
extern "C" const char emu_sdk_core_size_darkforces[];
extern "C" const char emu_sdk_core_size_gba[];
extern "C" const char emu_sdk_core_size_snes[];
extern "C" const char emu_sdk_core_size_32x[];
extern "C" const char emu_sdk_core_size_scummvm[];
extern "C" const char emu_sdk_core_size_mgs[];
extern "C" const char emu_sdk_core_size_tpm[];
extern "C" const char emu_sdk_core_size_jk[];
extern "C" const char emu_sdk_core_size_quake[];
extern "C" const char emu_sdk_core_size_pc[];

/// The emulator-SDK core files this firmware ships: {core, file size}. They
/// go in the shared folder of core files (shared_core_folder()), where the
/// link's hosts copy a build's where the card's differs.
inline std::vector<std::pair<std::string, uint32_t>> sdk_core_files() {
  return {
#if defined(ENABLE_NES)
      {"nes", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_nes))},
#endif
#if defined(ENABLE_GENESIS)
      {"genesis", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_genesis))},
#endif
#if defined(ENABLE_GBC)
      {"gb", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_gb))},
      {"gbc", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_gbc))},
#endif
#if defined(ENABLE_SMS)
      {"sms", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_sms))},
      {"gg", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_gg))},
#endif
#if defined(ENABLE_MSX)
      {"msx", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_msx))},
#endif
#if defined(ENABLE_DOOM)
      {"doom", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_doom))},
#endif
#if defined(ENABLE_PICO8)
      {"pico8", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_pico8))},
#endif
#if defined(ENABLE_DARKFORCES)
      {"darkforces", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_darkforces))},
#endif
#if defined(ENABLE_GBA)
      {"gba", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_gba))},
#endif
#if defined(ENABLE_SNES)
      {"snes", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_snes))},
#endif
#if defined(ENABLE_32X)
      {"32x", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_32x))},
#endif
#if defined(ENABLE_SCUMMVM)
      {"scummvm", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_scummvm))},
#endif
#if defined(ENABLE_MGS)
      {"mgs", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_mgs))},
#endif
#if defined(ENABLE_TPM)
      {"tpm", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_tpm))},
#endif
#if defined(ENABLE_JK)
      {"jk", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_jk))},
#endif
#if defined(ENABLE_QUAKE)
      {"quake", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_quake))},
#endif
#if defined(ENABLE_PC)
      {"pc", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emu_sdk_core_size_pc))},
#endif
  };
}

/// Whether <core>.core is one of them
inline bool ships_core(const char *core) {
  const auto files = sdk_core_files();
  return std::any_of(files.begin(), files.end(), [&](const auto &file) { return file.first == core; });
}

/// This build's own folder of core files on the card: /sdcard/cores/<the
/// first 8 hex digits of its ELF SHA-256>. Empty now (every core is an
/// emulator-SDK core file, in the shared folder); the link's hosts still
/// make it (tools/post_link.py's cores.json)
inline std::string core_folder() {
  const uint8_t *sha = esp_app_get_description()->app_elf_sha256;
  char dir[40];
  snprintf(dir, sizeof dir, "%s/cores/%02x%02x%02x%02x", Tab5Emu::mount_point, sha[0], sha[1], sha[2], sha[3]);
  return dir;
}

/// The shared folder of core files on the card: /sdcard/cores, the parent of
/// the builds' own folders. Emulator-SDK core files (<core>.core) run on any
/// firmware with the SDK, so they stay there across updates; the hosts only
/// delete the other builds' folders.
inline std::string shared_core_folder() { return std::string(Tab5Emu::mount_point) + "/cores"; }

/// The cart of the emulator-SDK core file <core>.core in the shared core
/// folder (sdk_cart.hpp), or nullptr with `error` set (`reasons`: the game's
/// own words for some)
inline std::unique_ptr<Cart> make_sdk_cart(const char *core, const Cart::Config &config, std::string &error,
                                           const SdkCart::Reasons &reasons = {}) {
  char path[64], why[200];
  snprintf(path, sizeof path, "%s/%s.core", shared_core_folder().c_str(), core);
  if (struct stat st; stat(path, &st) != 0) {
    // (the hosts copy the build's)
    snprintf(why, sizeof why, "Its core file, %s, is not on the SD card.%s", path + strlen(Tab5Emu::mount_point) + 1,
             ships_core(core) ? " An update with emulink or the web console copies this firmware's core files there." : "");
    error = why;
    return nullptr;
  }
  const emu::sdk::CoreInfo *info = emu::sdk::loader::load(path, why, sizeof why);
  if (!info) {
    error = why;
    return nullptr;
  }
  // a game the firmware does not read into its buffer for game files: the
  // buffer is the core's scratch block (SdkCart: LaunchInfo::scratch), the
  // size the core asks for (1.6) if there is room for it, the ROM arena first
  if (!config.copy_romdata) {
    auto &emu = Tab5Emu::get();
    const bool asks = info->size >= offsetof(emu::sdk::CoreInfo, scratch_bytes) + sizeof(info->scratch_bytes) &&
                      info->scratch_bytes > kSdkScratchBytes;
    bool reserved = asks && emu.reserve_romdata(info->scratch_bytes, true);
    if (!reserved && asks) {
      // the heap split up (a game before it can leave it so): the biggest
      // block there is, less room for the game's own allocations, when that
      // beats the default; the core takes what it gets (LaunchInfo::
      // scratch_size: the PC's, 18 MB asked, failed after an NES game with
      // ~19 MB in one block)
      const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      constexpr size_t kRoom = 512 * 1024;
      if (largest > kSdkScratchBytes + kRoom) {
        // (never more than it asked for: what it leaves is the firmware's)
        reserved = emu.reserve_romdata(std::min<size_t>(info->scratch_bytes, (largest - kRoom) & ~size_t(4095)), true);
      }
    }
    if (!reserved && !emu.reserve_romdata(kSdkScratchBytes, true)) {
      emu::sdk::loader::unload();
      error = "Not enough memory for the game's 4 MB buffer.";
      return nullptr;
    }
  }
  // its settings (the pause menu's rows: sdk_settings.hpp), before the cart
  // makes its menu
  // (1.7: a core's per-game settings are the game's, by its ROM file's name)
  const std::string rom_path = config.info.rom_path;
  const std::string game = rom_path.substr(rom_path.rfind('/') + 1);
  emu::sdk::core_settings::open(*info, core_settings_path(info->name).c_str(), game.c_str());
  // (the 32X's run-ahead was the firmware's own per-game flag: carried over
  // the first time)
  if (!strcmp(info->name, "32x") && emu::sdk::core_settings::count() > 0 && !emu::sdk::core_settings::stored(0) &&
      AppSettings::get().game_flag(rom_path, GAME_FLAG_32X_RUN_AHEAD)) {
    emu::sdk::core_settings::set(0, 1);
  }
  auto cart = std::make_unique<SdkCart>(config, *info);
  if (!cart->started()) {
    error = cart->start_error(reasons);
    return nullptr; // (its destructor unloads the core)
  }
  return cart;
}

/// The cart that plays `info`'s game, or nullptr with `error` set to why it
/// cannot start (a sentence or two for the player).
inline std::unique_ptr<Cart> make_cart(const RomInfo &info, std::string &error) {
#if CONFIG_TAB5_EMU_AUTOSTART_DELAY_MS > 0
  fmt::print("make_cart: psram free {} (largest {}), internal free {} (largest {})\n",
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
#endif
  // (what plays it, cores.csv said: rom_info's parse_metadata(). A core that
  // reads its own files, all but the cartridge consoles', gets the buffer for
  // game files as its scratch block)
  const std::string &core = info.platform.core();
  if (core.empty()) {
    error = "Nothing on this device plays it.";
    return nullptr;
  }
  SdkCart::Reasons reasons{};
  if (core == "tpm") {
    reasons = {.not_found = "It needs your disc: copy its image (the .bin) to the game's folder on the SD card.",
               .unsupported = "Its disc image is not the one it needs: the USA version, Rev 1, a .bin of 2352-byte sectors."};
  }
  return make_sdk_cart(core.c_str(), Cart::Config{
      .info = info, .copy_romdata = info.platform.load(), .verbosity = espp::Logger::Verbosity::INFO}, error, reasons);
}
