#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "persistent_data.hpp"

/// The launcher settings that survive a power cycle, version 1. Kept in
/// settings.bin at the root of the SD card by espp::PersistentData: a new
/// field means a new version struct (with a migrate() from this one) in
/// front of the type list in AppSettings, never a change to this one.
struct SettingsV1 {
  static constexpr uint32_t VERSION = 1;
  uint8_t volume{60};         ///< 0..100
  bool muted{false};
  uint8_t brightness{80};     ///< 0..100
  uint8_t video_setting{1};   ///< VideoSetting (0 original, 1 fit, 2 fill)
  bool resume_last_save{true}; ///< starting a game loads the slot it was last saved to / loaded from
  std::string last_rom;       ///< rom_path of the last game started (selected again at boot)
  std::map<std::string, uint8_t> last_slot; ///< rom_path -> the save slot last saved to / loaded from
};

/// Version 2: per-game touch stick sensitivities.
struct SettingsV2 {
  static constexpr uint32_t VERSION = 2;
  uint8_t volume{60};
  bool muted{false};
  uint8_t brightness{80};
  uint8_t video_setting{1};
  bool resume_last_save{true};
  std::string last_rom;
  std::map<std::string, uint8_t> last_slot;
  /// rom_path -> the touch move / look stick sensitivity, percent (absent: 100)
  std::map<std::string, uint16_t> touch_move;
  std::map<std::string, uint16_t> touch_look;

  static SettingsV2 migrate(const SettingsV1 &v1) {
    SettingsV2 s;
    s.volume = v1.volume;
    s.muted = v1.muted;
    s.brightness = v1.brightness;
    s.video_setting = v1.video_setting;
    s.resume_last_save = v1.resume_last_save;
    s.last_rom = v1.last_rom;
    s.last_slot = v1.last_slot;
    return s;
  }
};

/// Per-game options, bits of SettingsV3::game_flags
enum GameFlag : uint8_t {
  GAME_FLAG_32X_RUN_AHEAD = 1 << 0, ///< the 32X's SH-2s may run further ahead (faster, timing less exact)
};

/// Version 3: per-game option flags.
struct SettingsV3 {
  static constexpr uint32_t VERSION = 3;
  uint8_t volume{60};
  bool muted{false};
  uint8_t brightness{80};
  uint8_t video_setting{1};
  bool resume_last_save{true};
  std::string last_rom;
  std::map<std::string, uint8_t> last_slot;
  std::map<std::string, uint16_t> touch_move;
  std::map<std::string, uint16_t> touch_look;
  /// rom_path -> GameFlag bits (absent: none)
  std::map<std::string, uint8_t> game_flags;

  static SettingsV3 migrate(const SettingsV2 &v2) {
    SettingsV3 s;
    s.volume = v2.volume;
    s.muted = v2.muted;
    s.brightness = v2.brightness;
    s.video_setting = v2.video_setting;
    s.resume_last_save = v2.resume_last_save;
    s.last_rom = v2.last_rom;
    s.last_slot = v2.last_slot;
    s.touch_move = v2.touch_move;
    s.touch_look = v2.touch_look;
    return s;
  }
};

/// The current settings version.
using Settings = SettingsV3;

/// The settings file and an in-RAM copy of it. Changes are made in RAM
/// (modify()) and written when save() is called; the launcher calls save()
/// a moment after the last change, so dragging a slider is one write.
/// Thread-safe.
class AppSettings {
public:
  static AppSettings &get() {
    static AppSettings instance;
    return instance;
  }

  /// Load the file, or create it from `defaults` when there is none. A file
  /// that cannot be read (corrupt, or written by newer firmware) is reported
  /// and replaced by `defaults` in RAM; the file itself is only overwritten by
  /// the next save().
  bool init(const std::string &file_path, const Settings &defaults);

  /// A copy of the current settings.
  Settings get_settings() const;

  /// Change the settings in RAM (written by the next save()).
  template <typename Fn> void modify(Fn &&fn) {
    std::lock_guard<std::mutex> lk(mutex_);
    Settings s = data_ ? data_->get() : fallback_;
    const Settings before = s;
    fn(s);
    if (!same(before, s)) {
      if (data_)
        data_->set(s);
      else
        fallback_ = s;
      dirty_ = true;
      last_change_ = std::chrono::steady_clock::now();
    }
  }

  /// Write the settings if they changed since the last save.
  bool save();

  /// save(), but only once `quiet` has passed since the last change (call it
  /// periodically: a burst of changes is written once, after it ends).
  bool save_if_idle(std::chrono::milliseconds quiet = std::chrono::milliseconds(1500));

  /// The save slot last used for `rom_path`, if any.
  std::optional<int> last_slot(const std::string &rom_path) const;
  /// Remember `slot` as the last one used for `rom_path`.
  void set_last_slot(const std::string &rom_path, int slot);
  void clear_last_slot(const std::string &rom_path);

  /// The touch stick sensitivities (move, look; percent) chosen for `rom_path`
  std::pair<int, int> touch_sensitivity(const std::string &rom_path) const;
  void set_touch_sensitivity(const std::string &rom_path, int move_percent, int look_percent);

  /// Whether `flag` (a GameFlag) is set for `rom_path`
  bool game_flag(const std::string &rom_path, uint8_t flag) const;
  void set_game_flag(const std::string &rom_path, uint8_t flag, bool on);

protected:
  AppSettings() = default;
  static bool same(const Settings &a, const Settings &b);

  using Store = espp::PersistentData<SettingsV3, SettingsV2, SettingsV1>;
  mutable std::mutex mutex_;
  std::unique_ptr<Store> data_;
  Settings fallback_{}; ///< used when init() was not called (no SD card)
  bool dirty_{false};
  std::chrono::steady_clock::time_point last_change_{};
};
