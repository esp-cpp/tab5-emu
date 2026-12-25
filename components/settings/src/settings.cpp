#include "settings.hpp"

#include <tuple>

#include "format.hpp"

bool AppSettings::same(const Settings &a, const Settings &b) {
  return std::tie(a.volume, a.muted, a.brightness, a.video_setting, a.resume_last_save, a.last_rom, a.last_slot,
                  a.touch_move, a.touch_look, a.game_flags) ==
         std::tie(b.volume, b.muted, b.brightness, b.video_setting, b.resume_last_save, b.last_rom, b.last_slot,
                  b.touch_move, b.touch_look, b.game_flags);
}

bool AppSettings::init(const std::string &file_path, const Settings &defaults) {
  std::lock_guard<std::mutex> lk(mutex_);
  data_ = std::make_unique<Store>(Store::Config{.file_path = file_path, .auto_load = false});
  std::error_code ec;
  if (data_->load_or_create(defaults, ec)) {
    dirty_ = false;
    return true;
  }
  fmt::print("settings: cannot load {} ({}); using defaults\n", file_path, ec.message());
  data_->set(defaults);
  dirty_ = false;
  return false;
}

Settings AppSettings::get_settings() const {
  std::lock_guard<std::mutex> lk(mutex_);
  return data_ ? data_->get() : fallback_;
}

bool AppSettings::save() {
  std::lock_guard<std::mutex> lk(mutex_);
  if (!dirty_ || !data_) {
    return true;
  }
  std::error_code ec;
  if (!data_->save(ec)) {
    fmt::print("settings: save failed: {}\n", ec.message());
    return false;
  }
  dirty_ = false;
  return true;
}

bool AppSettings::save_if_idle(std::chrono::milliseconds quiet) {
  {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!dirty_ || std::chrono::steady_clock::now() - last_change_ < quiet) {
      return true;
    }
  }
  return save();
}

std::optional<int> AppSettings::last_slot(const std::string &rom_path) const {
  std::lock_guard<std::mutex> lk(mutex_);
  const Settings s = data_ ? data_->get() : fallback_;
  if (auto it = s.last_slot.find(rom_path); it != s.last_slot.end()) {
    return it->second;
  }
  return std::nullopt;
}

void AppSettings::set_last_slot(const std::string &rom_path, int slot) {
  modify([&](Settings &s) { s.last_slot[rom_path] = static_cast<uint8_t>(slot); });
}

void AppSettings::clear_last_slot(const std::string &rom_path) {
  modify([&](Settings &s) { s.last_slot.erase(rom_path); });
}

std::pair<int, int> AppSettings::touch_sensitivity(const std::string &rom_path) const {
  std::lock_guard<std::mutex> lk(mutex_);
  const Settings s = data_ ? data_->get() : fallback_;
  auto find = [&](const std::map<std::string, uint16_t> &m) {
    const auto it = m.find(rom_path);
    return it != m.end() ? static_cast<int>(it->second) : 100;
  };
  return {find(s.touch_move), find(s.touch_look)};
}

void AppSettings::set_touch_sensitivity(const std::string &rom_path, int move_percent, int look_percent) {
  modify([&](Settings &s) {
    // the default is no entry
    auto put = [&](std::map<std::string, uint16_t> &m, int v) {
      if (v == 100) {
        m.erase(rom_path);
      } else {
        m[rom_path] = static_cast<uint16_t>(v);
      }
    };
    put(s.touch_move, move_percent);
    put(s.touch_look, look_percent);
  });
}

bool AppSettings::game_flag(const std::string &rom_path, uint8_t flag) const {
  std::lock_guard<std::mutex> lk(mutex_);
  const Settings s = data_ ? data_->get() : fallback_;
  const auto it = s.game_flags.find(rom_path);
  return it != s.game_flags.end() && (it->second & flag);
}

void AppSettings::set_game_flag(const std::string &rom_path, uint8_t flag, bool on) {
  modify([&](Settings &s) {
    // no flags is no entry
    auto &f = s.game_flags[rom_path];
    f = static_cast<uint8_t>((f & ~flag) | (on ? flag : 0));
    if (!f) {
      s.game_flags.erase(rom_path);
    }
  });
}
