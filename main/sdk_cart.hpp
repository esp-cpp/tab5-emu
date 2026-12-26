#pragma once

#include <atomic>
#include <string>

#include "cart.hpp"
#include "emu/core_settings.hpp"
#include "emu/loader.hpp"
#include "emu/sdk.hpp"

/// The frames the running core has run (sdk_host.cpp: one per
/// stats::frame_time)
extern std::atomic<uint32_t> g_sdk_core_frames;
// (1.11, main/sdk_host.cpp) the display size the core asked for, and its touch layout
extern std::atomic<uint32_t> g_sdk_display_size;
extern std::atomic<bool> g_sdk_touch_layout;

/// The scratch block a core gets when the firmware does not read its game
/// (LaunchInfo::scratch): the buffer for game files, as the linked-in MSX,
/// Doom and Dark Forces had it
inline constexpr size_t kSdkScratchBytes = 4 * 1024 * 1024;

/// A game whose core is an emulator-SDK core file (esp-cpp/emu-sdk):
/// <core>.core, built apart from the firmware's link, in the firmware's core
/// folder on the card (carts.hpp). make_sdk_cart() loads it
/// (emu::sdk::loader::load) and hands its CoreInfo here; the cart
/// starts the game, drives it through emu::sdk::Core and, when it ends, stops
/// it and unloads the core.
class SdkCart : public Cart {
public:
  SdkCart(const Cart::Config &config, const emu::sdk::CoreInfo &info)
      : Cart(config)
      , info_(info)
      , core_(*info.core) {
    handle_video_setting();
    const std::string rom = get_rom_filename();
    // (the buffer for game files: the game, or the core's scratch block
    // when the firmware did not read the game, make_sdk_cart())
    auto &emu = Tab5Emu::get();
    reads_own_files_ = !romdata_;
    const emu::sdk::LaunchInfo game{
        .size = sizeof(emu::sdk::LaunchInfo),
        .rom_path = rom.c_str(),
        .rom_data = romdata_,
        .rom_size = static_cast<uint32_t>(rom_size_bytes_),
        .scratch = reads_own_files_ ? emu.romdata() : nullptr,
        .scratch_size = reads_own_files_ && emu.romdata() ? static_cast<uint32_t>(emu.romdata_size()) : 0,
        // (1.9) the folder for a game's own files (a memory card)
        .save_dir = savedir_.c_str(),
    };
    g_sdk_core_frames.store(0, std::memory_order_relaxed);
    g_sdk_display_size.store(0);
    g_sdk_touch_layout.store(false);
    status_ = core_.start(game);
    if (status_ != emu::sdk::Status::Ok) {
      logger_.error("the {} core did not start the game ({})", info_.name, static_cast<int>(status_));
    }
  }

  virtual ~SdkCart() override {
    // the display done with the core's last frame (its palette is the
    // core's: stop() frees it)
    auto &emu = Tab5Emu::get();
    emu.wait_frames_done();
    if (started()) {
      core_.stop();
    }
    // nothing of the core's may stay in use: its palette, its audio rate, its
    // touch mode (1.5)
    emu.palette(nullptr, 0);
    emu.overlay_size(0, 0); // (1.11: its HUD layer)
    emu.audio_sample_rate(48000);
    emu.set_touch_controls_mode(TouchControls::Mode::GAMEPAD);
    // (1.11: its touch layout, whose labels were the core's)
    if (g_sdk_touch_layout.exchange(false)) {
      emu.set_touch_gamepad(VirtualGamepad{});
    }
    g_sdk_display_size.store(0);
    // (its settings' labels and choices are the core's)
    emu::sdk::core_settings::close();
    emu::sdk::loader::unload();
  }

  bool started() const { return status_ == emu::sdk::Status::Ok; }

  /// A game's own words for why it cannot start, where the usual ones say too
  /// little (null: those)
  struct Reasons {
    const char *not_found{nullptr};
    const char *unsupported{nullptr};
  };

  /// Why start() failed, for the launcher
  std::string start_error(const Reasons &reasons) const {
    switch (status_) {
    case emu::sdk::Status::NoMemory:
      return "Not enough free memory in one piece. Restart the Tab5 and try again.";
    case emu::sdk::Status::NotFound:
      return reasons.not_found ? reasons.not_found : "A file the game needs is missing.";
    case emu::sdk::Status::Unsupported:
      return reasons.unsupported ? reasons.unsupported : "The emulator cannot run this game.";
    default:
      return "The emulator could not start the game.";
    }
  }

  virtual bool supports_resume() const override { return true; }

  virtual uint32_t game_frames() const override { return g_sdk_core_frames.load(std::memory_order_relaxed); }

  virtual void reset() override {
    Cart::reset();
    core_.reset();
  }

  virtual void load() override {
    // (only a state the core took counts as loaded)
    if (core_.load_state(get_save_path().c_str())) {
      Cart::load();
    }
  }

  virtual void save() override {
    // (the slot gets the picture only with a state the core took: Quake has
    // none during its title demo, an intermission or with the player dead)
    if (core_.save_state(get_save_path(true).c_str())) {
      Cart::save();
    }
  }

  virtual bool game_over() const override { return emu::sdk::loader::game_ended(); }

  virtual bool run() override {
    core_.run();
    // (1.11: frames of another shape, which the display settings scale)
    if (const uint32_t size = g_sdk_display_size.load(); size != display_size_) {
      display_size_ = size;
      handle_video_setting();
    }
    // (1.4: a game that ended on its own, a PICO-8 cart that ran to its end:
    // back to the game list)
    if (game_over()) {
      running_ = false;
      return false;
    }
    return Cart::run();
  }

protected:
  virtual std::string state_error_reason() override {
    // (a 1.13 core has the call)
    const char *reason = info_.sdk_version >= ((1u << 16) | 13) ? core_.state_error() : nullptr;
    return reason ? reason : "";
  }

  virtual void pre_menu() override {
    Cart::pre_menu();
    core_.paused(true);
  }

  // (a core that reads its own files reads them from the game's folder)
  bool uses_rom_folder() const override { return reads_own_files_; }

  // a screenshot reads the frame: a core with its own tasks pauses them, as
  // for the pause menu
  void capture_hold(bool hold) override { core_.paused(hold); }

  virtual void post_menu() override {
    Cart::post_menu();
    // the player changed the core's settings (a 1.1 core has the call)
    if (emu::sdk::core_settings::changed() && info_.sdk_version >= ((1u << 16) | 1)) {
      core_.settings_changed();
    }
    core_.paused(false);
  }

  /// The picture's own size (what screenshots and the USB link's capture
  /// store)
  virtual std::pair<size_t, size_t> get_video_size() const override {
    const emu::sdk::Frame f = core_.frame();
    return {f.width, f.height};
  }

  virtual std::span<uint8_t> get_video_buffer() const override {
    const emu::sdk::Frame f = core_.frame();
    if (!f.pixels || f.stride != f.width) {
      return {};
    }
    return {reinterpret_cast<uint8_t *>(const_cast<uint16_t *>(f.pixels)), size_t{f.width} * f.height * 2};
  }

  // (the size the core last asked for, 1.11, or its CoreInfo's)
  size_t display_width() const { return display_size_ ? display_size_ >> 16 : info_.display_width; }
  size_t display_height() const { return display_size_ ? display_size_ & 0xFFFF : info_.display_height; }
  virtual void set_original_video_setting() override { display_original(display_width(), display_height()); }
  virtual void set_fit_video_setting() override { display_fit(display_width(), display_height()); }
  virtual void set_fill_video_setting() override { display_fill(); }

  virtual std::string get_save_extension() const override { return info_.save_extension; }

  const emu::sdk::CoreInfo &info_;
  emu::sdk::Core &core_;
  uint32_t display_size_{0};
  emu::sdk::Status status_{emu::sdk::Status::Error};
  bool reads_own_files_{false};
};
