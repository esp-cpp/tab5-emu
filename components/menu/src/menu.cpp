#include "menu.hpp"
#include "settings.hpp"

#include <cmath>
#include <cstdio>

#include <esp_heap_caps.h>

// The screenshots' memory (150 KB for the PC, up to 600) is allocated when the
// menu shows them and freed when it closes, not held while the game runs: Jedi
// Knight's level load needs that room. heap_caps_malloc does not throw: if a
// game leaves no such block, the menu shows no screenshot.
bool Menu::ImageBuffer::load(const std::string &path, lv_image_dsc_t &desc) {
  FILE *file = path.empty() ? nullptr : fopen(path.c_str(), "rb");
  if (!file) return false;
  // (the file: its width and height, 16 bits each, then its pixels)
  uint8_t header[4];
  const bool ok = fread(header, 1, sizeof(header), file) == sizeof(header);
  fclose(file);
  const size_t bytes = ok ? size_t(header[0] << 8 | header[1]) * (header[2] << 8 | header[3]) * 2 : 0;
  if (!bytes || bytes > SCREENSHOT_MAX_BYTES) return false;
  if (bytes > size) {
    release();
    data = static_cast<uint8_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!data) return false;
    size = bytes;
  }
  return emu_ui::load_screenshot(path.c_str(), std::span<uint8_t>(data, size), desc);
}

void Menu::ImageBuffer::release() {
  heap_caps_free(data);
  data = nullptr;
  size = 0;
}

Menu::Menu(const Config &config)
    : paused_image_path_(config.paused_image_path)
    , action_callback_(config.action_callback)
    , slot_image_callback_(config.slot_image_callback)
    , logger_({.tag = "Menu", .level = config.log_level}) {
  using K = emu_ui::Row::Kind;
  auto &emu = Tab5Emu::get();
  std::vector<emu_ui::Row> settings;
  settings.push_back({.label = "Volume", .kind = K::SLIDER, .step = 5,
                      .get = [&emu] { return (int)std::lround(emu.volume()); },
                      .set = [&emu](int v) { emu.volume(v); },
                      .symbol = LV_SYMBOL_VOLUME_MAX});
  settings.push_back({.label = "Mute", .kind = K::TOGGLE, .get = [&emu] { return emu.is_muted() ? 1 : 0; },
                      .set = [&emu](int v) { emu.mute(v != 0); },
                      .symbol = LV_SYMBOL_MUTE});
  settings.push_back({.label = "Brightness", .kind = K::SLIDER, .min = 5, .step = 5,
                      .get = [&emu] { return (int)std::lround(emu.brightness()); },
                      .set = [&emu](int v) { emu.brightness(v); },
                      .symbol = LV_SYMBOL_EYE_OPEN});
  settings.push_back({.label = "Video scaling", .kind = K::CHOICE, .choices = {"Original", "Fit", "Fill"},
                      .get = [&emu] { return (int)emu.video_setting(); },
                      .set = [&emu](int v) { emu.video_setting(static_cast<VideoSetting>(v)); },
                      .symbol = LV_SYMBOL_IMAGE});
  if (config.touch_sticks) {
    // this game's, kept with its rom_path (written when the menu closes)
    auto set = [&emu, rom = config.rom_path](int move, int look) {
      emu.set_touch_sensitivity(move, look);
      AppSettings::get().set_touch_sensitivity(rom, emu.touch_move_percent(), emu.touch_look_percent());
    };
    auto note = [] { return std::string("Touch stick, percent (100: default)"); };
    settings.push_back({.label = "Move sensitivity", .kind = K::NUMBER,
                        .min = Tab5Emu::kTouchSensitivityMin, .max = Tab5Emu::kTouchSensitivityMax, .step = 5,
                        .get = [&emu] { return emu.touch_move_percent(); },
                        .set = [&emu, set](int v) { set(v, emu.touch_look_percent()); },
                        .note = note,
                        .symbol = LV_SYMBOL_SHUFFLE});
    settings.push_back({.label = "Look sensitivity", .kind = K::NUMBER,
                        .min = Tab5Emu::kTouchSensitivityMin, .max = Tab5Emu::kTouchSensitivityMax, .step = 5,
                        .get = [&emu] { return emu.touch_look_percent(); },
                        .set = [&emu, set](int v) { set(emu.touch_move_percent(), v); },
                        .note = note,
                        .symbol = LV_SYMBOL_REFRESH});
  }
  for (const auto &row : config.game_settings)
    settings.push_back(row);
  {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    view_ = std::make_unique<emu_ui::PauseMenu>(emu_ui::PauseMenu::Config{
        .metrics = emu_ui::Metrics::large_1280x720(),
        .keypad = emu.keypad_indev(),
        .slots = static_cast<int>(MAX_SLOT) + 1,
        .on_action = [this](emu_ui::PauseMenu::Action a) { on_action(a); },
        .on_slot =
            [this](int slot) {
              selected_slot_ = slot;
              update_slot_display();
            },
        .settings = std::move(settings),
    });
    view_->set_game(config.game_title, config.console_key);
  }
  using namespace std::placeholders;
  espp::EventManager::get().add_subscriber(volume_changed_topic, "menu", std::bind(&Menu::on_volume, this, _1),
                                           {.name = "menu volume",
                                            .stack_size_bytes = 4 * 1024,
                                            .stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT});
  logger_.info("Menu created");
}

Menu::~Menu() {
  espp::EventManager::get().remove_subscriber(volume_changed_topic, "menu");
  task_.stop();
  std::lock_guard<std::recursive_mutex> lk(mutex_);
  view_.reset();
  pause_image_data_.release();
  slot_image_data_.release();
}

void Menu::select_slot(int slot) {
  if (slot < 0) slot = MAX_SLOT;
  if (slot > (int)MAX_SLOT) slot = 0;
  selected_slot_ = slot;
  std::lock_guard<std::recursive_mutex> lk(mutex_);
  view_->set_slot(slot); // (calls on_slot when it changes)
  update_slot_display();
}

void Menu::pause() {
  paused_ = true;
  task_.stop();
  // wait out a timer callback already in lv_timer_handler() (stop() does not)
  std::lock_guard<std::recursive_mutex> lk(mutex_);
  // the game gets the screenshots' room back
  view_->set_pause_image(nullptr);
  view_->set_slot_image(nullptr);
  pause_image_data_.release();
  slot_image_data_.release();
}

void Menu::resume() {
  std::lock_guard<std::recursive_mutex> lk(mutex_);
  update_pause_image();
  update_slot_display();
  view_->set_fps(get_fps());
  const auto battery = Tab5Emu::get().battery_status();
  // no battery in the bay (running from USB): "--%", not an empty battery
  view_->set_battery(battery.is_present ? (int)std::lround(battery.charge_percent) : -1,
                     battery.is_present && battery.is_charging);
  view_->show();
  lv_obj_invalidate(view_->screen());
  task_.periodic(16 * 1000);
  paused_ = false;
}

void Menu::show_notice(const std::string &text) {
  std::lock_guard<std::recursive_mutex> lk(mutex_);
  view_->show_notice(text);
}

void Menu::click(Action action) {
  std::lock_guard<std::recursive_mutex> lk(mutex_);
  view_->click(static_cast<emu_ui::PauseMenu::Action>(action));
}

void Menu::on_action(emu_ui::PauseMenu::Action a) {
  // (the same order: RESUME, RESET, SAVE, LOAD, QUIT)
  const auto action = static_cast<Action>(a);
  action_callback_(action);
  if (action == Action::SAVE) {
    update_slot_display(); // the new screenshot
  } else if (action == Action::LOAD) {
    update_pause_image(); // the loaded state
  }
}

void Menu::update() {
  if (!paused_) {
    std::lock_guard<std::recursive_mutex> lk(mutex_);
    lv_timer_handler();
  }
}

void Menu::on_volume(const std::vector<uint8_t> &) {
  std::lock_guard<std::recursive_mutex> lk(mutex_);
  view_->refresh_settings();
}

void Menu::update_pause_image() {
  // (its memory may go: nothing shows it meanwhile)
  view_->set_pause_image(nullptr);
  const bool ok = pause_image_data_.load(paused_image_path_, pause_image_desc_);
  if (!ok) {
    logger_.warn("No picture of the paused game (PSRAM largest block {} KB)",
                 heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024);
  }
  view_->set_pause_image(ok ? &pause_image_desc_ : nullptr);
}

void Menu::update_slot_display() {
  std::lock_guard<std::recursive_mutex> lk(mutex_);
  const auto path = slot_image_callback_ ? slot_image_callback_() : std::string{};
  view_->set_slot_image(nullptr);
  const bool ok = slot_image_data_.load(path, slot_image_desc_);
  view_->set_slot_image(ok ? &slot_image_desc_ : nullptr, !path.empty());
}
