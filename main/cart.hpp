#pragma once

#include <atomic>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "sdkconfig.h"

#include "logger.hpp"

#include "menu.hpp"
#include "rom_info.hpp"
#include "settings.hpp"
#include "sdk_settings.hpp"
#include "tab5-emu.hpp"
#include "touch_gamepads.hpp"

#if defined(ENABLE_32X)
#include "sega32x.hpp"
#endif

/// This class is the base class for all carts (games / emulator cores).
/// It provides the following functionality:
/// - in-game pause menu (resume / reset / save / load / quit)
/// - screenshot capture for the save slots
/// - video setting (original / fit / fill)
class Cart {
public:
  using Pixel = Tab5Emu::Pixel;

  /// Configuration for the Cart class
  struct Config {
    RomInfo info;             ///< rom info
    bool copy_romdata = true; ///< copy the romdata into the shared rom buffer
    espp::Logger::Verbosity verbosity = espp::Logger::Verbosity::WARN; ///< verbosity for the logger
  };

  explicit Cart(const Config &config)
      : info_(config.info)
      , savedir_(FS_PREFIX + "/" + SAVE_DIR)
      , logger_({.tag = "Cart", .level = config.verbosity}) {
    logger_.info("ctor");
    auto &emu = Tab5Emu::get();
    emu.clear_screen();
    // drop a menu request left over from the GUI (e.g. a tap in the hot
    // corner while choosing the game) so the cart doesn't open the pause menu
    // before the game has started
    (void)emu.menu_requested();
    // every game starts with its console's touch virtual gamepad (a cart with
    // its own touch controls sets them, see Tab5Emu::set_touch_controls), and
    // the touch stick sensitivities the player chose for it
    emu.set_touch_gamepad(touch_gamepad_for(info_.platform));
    {
      const auto [move, look] = AppSettings::get().touch_sensitivity(get_rom_filename());
      emu.set_touch_sensitivity(move, look);
    }

    if (config.copy_romdata) {
      logger_.info("Copying romdata...");
      rom_size_bytes_ = emu.copy_file_to_romdata(get_rom_filename());
      romdata_ = emu.romdata();
    }

    menu_ = std::make_unique<Menu>(Menu::Config{
        .paused_image_path = get_paused_image_path(),
        .action_callback = std::bind(&Cart::on_menu_action, this, std::placeholders::_1),
        .slot_image_callback = [this]() -> std::string { return get_screenshot_path(false); },
        .game_title = info_.name,
        .console_key = console_info(console_of(info_.platform)).key,
        .rom_path = get_rom_filename(),
        .touch_sticks = has_touch_sticks(info_.platform),
        .game_settings = game_settings_for(info_),
        .log_level = espp::Logger::Verbosity::WARN});

    std::error_code ec;
    if (!std::filesystem::exists(savedir_, ec)) {
      std::filesystem::create_directories(savedir_, ec);
    }
  }

  virtual ~Cart() {
    logger_.info("Base dtor");
    Tab5Emu::get().unlocked(false); // (the next game starts locked)
    Tab5Emu::get().release_video_buffers();
    Tab5Emu::get().free_romdata();
  }

  /// Where the save states are (the launcher counts them)
  static std::string save_dir() { return FS_PREFIX + "/" + SAVE_DIR; }

  std::string get_rom_filename() const { return info_.rom_path; }

  virtual void reset() { logger_.info("Base reset"); }

  virtual void load() {
    logger_.info("Base loading...");
    state_done_ = true; // (an override that fails does not get here)
    copy_file(get_screenshot_path(true), get_paused_image_path());
  }

  virtual void save() {
    logger_.info("Base saving...");
    state_done_ = true;
    copy_file(get_paused_image_path(), get_screenshot_path(true));
  }

  /// Save the current (native resolution) frame to a file as
  /// [w:u16be][h:u16be][RGB565 pixels]
  virtual bool screenshot(std::string_view filename) {
    logger_.info("Base screenshot: {}", filename);
    auto [width, height] = get_video_size();
    std::span<uint8_t> frame = get_video_buffer();
    if (frame.empty()) {
      return false;
    }
    uint8_t header[4] = {(uint8_t)(width >> 8), (uint8_t)(width & 0xFF), (uint8_t)(height >> 8),
                         (uint8_t)(height & 0xFF)};
    std::ofstream file(filename.data(), std::ios::binary);
    if (!file.is_open()) {
      logger_.error("Failed to open file: {}", filename);
      return false;
    }
    file.write((char *)header, sizeof(header));
    file.write((char *)frame.data(), frame.size());
    file.close();
    return true;
  }

  virtual bool is_running() const { return running_; }

  /// Start from the save state in `slot` (the one this game was last saved
  /// to / loaded from), if the cart supports that and the slot holds a
  /// state. The load is done the way the pause menu does it, on the first
  /// frame for which resume_after_frames() has passed.
  void resume_from_slot(int slot) {
    if (!supports_resume()) {
      return;
    }
    menu_->select_slot(slot);
    if (get_save_path().empty()) {
      logger_.info("resume: no state in slot {}", slot);
      return;
    }
    resume_pending_ = true;
  }

  /// Quit the way the pause menu's Quit does (the game is paused first, then
  /// the cart stops; the caller stops calling run()); for the automated
  /// launch tests.
  void quit_as_from_menu() {
    pre_menu();
    running_ = false;
  }

  /// Save the state to `slot` (with its screenshot) the way the pause menu's
  /// Save does, without showing the menu; for the USB link's test control.
  /// Call from the task that runs the cart (between run() calls).
  bool save_from_host(int slot) {
    menu_->select_slot(slot);
    pre_menu();
    screenshot(get_paused_image_path());
    state_done_ = false;
    save();
    if (state_done_)
      remember_slot();
    if (running_)
      post_menu();
    return state_done_;
  }

  /// Load the state in `slot` the way the pause menu's Load does; false if
  /// the slot is empty. Same rules as save_from_host().
  bool load_from_host(int slot) {
    menu_->select_slot(slot);
    if (get_save_path().empty()) {
      return false;
    }
    pre_menu();
    state_done_ = false;
    load();
    if (state_done_)
      remember_slot();
    if (running_)
      post_menu();
    return state_done_;
  }

  const RomInfo &rom_info() const { return info_; }
  /// Frames the game has drawn so far (for the USB link's status: frame-rate
  /// tests); 0 where the cart does not count them.
  virtual uint32_t game_frames() const { return 0; }

  /// The frame a screenshot captures: its size and its RGB565 pixels (for
  /// the USB link's screenshot, which copies it without going through a file)
  std::pair<size_t, size_t> frame_size() const { return get_video_size(); }
  std::span<uint8_t> frame_pixels() const { return get_video_buffer(); }
  /// Hold the game still (true) while the USB link reads a screenshot
  /// straight from its frame buffer, and let it go on (false). The main loop
  /// is held meanwhile, which is enough for a core that runs in run(); a core
  /// with its own tasks pauses them, as for the pause menu.
  virtual void capture_hold(bool hold) {}

  /// The game reads other files from its ROM's folder while it runs (a PC
  /// port's data files): the USB link then leaves that folder alone
  virtual bool uses_rom_folder() const { return false; }

  /// Open the pause menu over the game, click the button of `action` there
  /// and resume, as a player would; for the automated launch tests.
  void menu_action_as_from_menu(Menu::Action action) {
    using namespace std::chrono_literals;
    auto &emu = Tab5Emu::get();
    pre_menu();
    screenshot(get_paused_image_path());
    menu_->resume();
    std::this_thread::sleep_for(1s);
    menu_->click(action);
    std::this_thread::sleep_for(1s);
    if (!menu_->is_paused()) {
      menu_->click(Menu::Action::RESUME);
    }
    (void)emu.menu_requested();
    emu.clear_screen();
    if (running_)
      post_menu();
  }

  /// Run one iteration of the game loop; returns false once the user quits.
  /// Quit the game at the next run() call, as the pause menu's Quit does
  /// (for the USB link's test control; any task).
  void request_quit() { quit_requested_ = true; }

  virtual bool run() {
    if (quit_requested_) {
      pre_menu();
      running_ = false;
      return false;
    }
    running_ = true;
    auto &emu = Tab5Emu::get();
    if (resume_pending_ && ++frames_run_ > resume_after_frames()) {
      resume_pending_ = false;
      logger_.info("resume: loading slot {}", get_selected_save_slot());
      pre_menu();
      load();
      post_menu();
    }
    // the menu is requested by the boot button, by the touch "menu" hot corner
    // or by start+select on a gamepad
    auto state = emu.gamepad_state();
    bool show_menu = emu.menu_requested() || (state.start && state.select);
    if (show_menu) {
      logger_.info("Menu pressed!");
      pre_menu();
      screenshot(get_paused_image_path());
      menu_->resume();
      while (!menu_->is_paused()) {
        using namespace std::chrono_literals;
        std::this_thread::sleep_for(100ms);
      }
      // taps on the menu also reach the in-game touch handler (and its
      // "menu" hot corner); drop any request they generated
      (void)emu.menu_requested();
      // settings changed in the menu (the per-game ones are not in the
      // launcher's save after the game)
      AppSettings::get().save();
      emu.clear_screen();
      if (running_)
        post_menu();
    }
    return running_;
  }

protected:
  static constexpr size_t SCREEN_WIDTH = Tab5Emu::lcd_width();
  static constexpr size_t SCREEN_HEIGHT = Tab5Emu::lcd_height();
  static inline const std::string FS_PREFIX = Tab5Emu::mount_point;
#if CONFIG_TAB5_EMU_AUTOQUIT_STATES
  // the automated save / load test writes its own saves, not the player's
  static inline const std::string SAVE_DIR = "saves-soak";
#else
  static inline const std::string SAVE_DIR = "saves";
#endif

  static void copy_file(const std::string &from, const std::string &to) {
    std::error_code ec;
    if (!std::filesystem::exists(from, ec)) {
      return;
    }
    if (std::filesystem::exists(to, ec)) {
      std::filesystem::remove(to, ec);
    }
    // stdio: an ifstream read error (EIO) throws, which aborts here
    FILE *src = fopen(from.c_str(), "rb");
    if (!src) return;
    FILE *dst = fopen(to.c_str(), "wb");
    if (dst) {
      char buf[1024];
      size_t n;
      while ((n = fread(buf, 1, sizeof(buf), src)) > 0 && fwrite(buf, 1, n, dst) == n) {
      }
      fclose(dst);
    }
    fclose(src);
  }

  virtual void on_menu_action(Menu::Action action) {
    switch (action) {
    case Menu::Action::RESUME:
      menu_->pause();
      break;
    case Menu::Action::RESET:
      reset();
      menu_->pause();
      break;
    case Menu::Action::QUIT:
      running_ = false;
      menu_->pause();
      break;
    case Menu::Action::SAVE:
    case Menu::Action::LOAD:
      // (the slot becomes the resume slot only if the core took it)
      state_done_ = false;
      action == Menu::Action::SAVE ? save() : load();
      if (state_done_)
        remember_slot();
      break;
    default:
      break;
    }
  }

  /// Whether resume_from_slot() may load a state right after the game
  /// started. The emulator cores say yes; the native ports keep their own
  /// saves and are started fresh.
  virtual bool supports_resume() const { return false; }
  /// Frames to run before the resume load (a core that needs its game to
  /// get going first, e.g. a PICO-8 cart's _init, says how long).
  virtual int resume_after_frames() const { return 0; }

  /// The slot just saved to / loaded from becomes the one resume uses.
  void remember_slot() const {
    auto &settings = AppSettings::get();
    settings.set_last_slot(get_rom_filename(), get_selected_save_slot());
    settings.save();
  }

  /// Whether the game's touch controls have sticks (the pause menu offers
  /// their sensitivities)
  static bool has_touch_sticks(Emulator platform) { return platform == Emulator::JEDI_KNIGHT; }

  /// A console's own rows in the pause menu (kept per game)
  static std::vector<emu_ui::Row> game_settings_for(const RomInfo &info) {
    std::vector<emu_ui::Row> rows;
#if defined(ENABLE_32X)
    if (info.platform == Emulator::SEGA_32X) {
      const std::string rom = info.rom_path;
      rows.push_back({.label = "32X run-ahead",
                      .kind = emu_ui::Row::Kind::TOGGLE,
                      .get = [rom] { return AppSettings::get().game_flag(rom, GAME_FLAG_32X_RUN_AHEAD) ? 1 : 0; },
                      .set =
                          [rom](int v) {
                            AppSettings::get().set_game_flag(rom, GAME_FLAG_32X_RUN_AHEAD, v != 0);
                            set_32x_run_ahead(v != 0);
                          },
                      .note = [] { return std::string("Faster; less exact timing: off if the game misbehaves"); },
                      .symbol = LV_SYMBOL_CHARGE});
    }
#endif
    // an emulator-SDK core's own (open while its cart is made: carts.hpp)
    for (auto &row : sdk_core_setting_rows()) {
      rows.push_back(std::move(row));
    }
    return rows;
  }

  virtual std::string get_save_extension() const { return ".sav"; }
  std::string get_screenshot_extension() const { return ".bin"; }

  virtual void pre_menu() {}
  virtual void post_menu() { handle_video_setting(); }

  virtual std::pair<size_t, size_t> get_video_size() const { return {SCREEN_WIDTH, SCREEN_HEIGHT}; }
  virtual std::span<uint8_t> get_video_buffer() const { return {}; }

  virtual void set_original_video_setting() = 0;
  virtual void set_fit_video_setting() = 0;
  virtual void set_fill_video_setting() = 0;

  /// Helpers for the video settings of a fixed native size (emulator cores):
  /// original = largest integer scale that fits, fit = largest scale that
  /// keeps the aspect ratio (in the PPA's 1/16 steps), fill = whole screen.
  void display_original(size_t w, size_t h) {
    const size_t s = std::max<size_t>(1, std::min(SCREEN_WIDTH / w, SCREEN_HEIGHT / h));
    Tab5Emu::get().display_size(w * s, h * s);
  }
  void display_fit(size_t w, size_t h) {
    float s = std::min(static_cast<float>(SCREEN_WIDTH) / w, static_cast<float>(SCREEN_HEIGHT) / h);
    s = std::floor(s * 16.0f) / 16.0f;
    Tab5Emu::get().display_size(static_cast<size_t>(w * s), static_cast<size_t>(h * s));
  }
  void display_fill() { Tab5Emu::get().display_size(SCREEN_WIDTH, SCREEN_HEIGHT); }

  virtual void handle_video_setting() {
    switch (Tab5Emu::get().video_setting()) {
    case VideoSetting::ORIGINAL:
      set_original_video_setting();
      break;
    case VideoSetting::FIT:
      set_fit_video_setting();
      break;
    case VideoSetting::FILL:
      set_fill_video_setting();
      break;
    default:
      break;
    }
  }

  int get_selected_save_slot() const { return menu_->get_selected_slot(); }

  std::string get_save_path(bool bypass_exist_check = false) const {
    namespace fs = std::filesystem;
    auto save_path = savedir_ + "/" + fs::path(get_rom_filename()).stem().string() +
                     fmt::format("_{}", get_selected_save_slot()) + get_save_extension();
    std::error_code ec;
    if (bypass_exist_check || fs::exists(save_path, ec)) {
      return save_path;
    }
    return "";
  }

  /// The image file of a PlayStation game's memory card (the raw 128 KB
  /// format PC emulators read), named after the game's data directory
  /// (saves/tpm_card1.mcd): the game's own saves, which unlike save states
  /// do not depend on the firmware build.
  std::string get_memory_card_path(int card = 1) const {
    namespace fs = std::filesystem;
    const auto game = fs::path(get_rom_filename()).parent_path().filename().string();
    return savedir_ + "/" + game + fmt::format("_card{}.mcd", card);
  }

  std::string get_paused_image_path() const { return savedir_ + "/paused" + get_screenshot_extension(); }

  std::string get_screenshot_path(bool bypass_exist_check = false) const {
    auto save_path = get_save_path(bypass_exist_check);
    if (!save_path.empty()) {
      return save_path + get_screenshot_extension();
    }
    return "";
  }

  // set by the base save() / load(), which a failing override does not call
  bool state_done_{false};
  std::atomic<bool> running_{false};
  bool resume_pending_{false};
  std::atomic<bool> quit_requested_{false};
  int frames_run_{0};
  size_t rom_size_bytes_{0};
  uint8_t *romdata_{nullptr};
  RomInfo info_;
  std::string savedir_;
  std::unique_ptr<Menu> menu_;
  espp::Logger logger_;
};
