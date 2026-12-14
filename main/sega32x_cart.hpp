#pragma once

#include "cart.hpp"

#if defined(ENABLE_32X)
#include "sega32x.hpp"
#endif

class Sega32xCart : public Cart {
public:
  // an emulator core: a state loads right after the game starts
  virtual bool supports_resume() const override { return true; }
  explicit Sega32xCart(const Cart::Config &config) : Cart(config) {
    handle_video_setting();
    init();
  }
  ~Sega32xCart() override {
    logger_.info("~Sega32xCart()");
    deinit();
  }
  void reset() override {
    Cart::reset();
#if defined(ENABLE_32X)
    reset_32x();
#endif
  }
  void load() override {
#if defined(ENABLE_32X)
    // (the base marks the state done: only once the core took it)
    if (load_32x(get_save_path()))
      Cart::load();
#else
    Cart::load();
#endif
  }
  void save() override {
#if defined(ENABLE_32X)
    if (save_32x(get_save_path(true)))
      Cart::save();
#else
    Cart::save();
#endif
  }
  void init() {
#if defined(ENABLE_32X)
    started_ = init_32x(get_rom_filename()); // the core reads the ROM file itself
    set_32x_run_ahead(AppSettings::get().game_flag(get_rom_filename(), GAME_FLAG_32X_RUN_AHEAD));
#endif
  }
  void deinit() {
#if defined(ENABLE_32X)
    deinit_32x();
#endif
  }
  bool run() override {
#if defined(ENABLE_32X)
    if (!started_) { // (the reason is in the log): back to the launcher
      running_ = false;
      return false;
    }
    run_32x_rom();
#endif
    return Cart::run();
  }

#if defined(ENABLE_32X)
  uint32_t game_frames() const override { return frames_32x(); }
#endif

protected:
  bool started_ = false;
  static constexpr size_t WIDTH = 320;
  static constexpr size_t HEIGHT = 224;
  void set_original_video_setting() override { display_original(WIDTH, HEIGHT); }
  void set_fit_video_setting() override { display_fit(WIDTH, HEIGHT); }
  void set_fill_video_setting() override { display_fill(); }
  std::pair<size_t, size_t> get_video_size() const override { return {WIDTH, HEIGHT}; }
  std::span<uint8_t> get_video_buffer() const override {
#if defined(ENABLE_32X)
    return get_32x_video_buffer();
#else
    return {};
#endif
  }
  std::string get_save_extension() const override { return "_32x.sav"; }
};
