// The Tab5's API, as much of it as Jedi Knight's glue (../../src) uses, for
// its emulator-SDK core build: the touch controls on emu-sdk 1.11's touch
// layouts, the USB gamepad's own buttons and detail, the HUD overlay, the
// engine heap in the core's scratch block, and compat's BoxEmu for the rest.
#pragma once
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "box-emu.hpp"
#include "emu/sdk.hpp"

// LVGL's symbols (its built-in fonts' icons, as UTF-8): the firmware draws
// the labels with them
#ifndef LV_SYMBOL_LEFT
#define LV_SYMBOL_LEFT "\xEF\x81\x93"
#define LV_SYMBOL_RIGHT "\xEF\x81\x94"
#define LV_SYMBOL_PAUSE "\xEF\x81\x8C"
#define LV_SYMBOL_NEXT "\xEF\x81\x91"
#endif

/// The firmware's TouchControls (components/tab5-emu/include/touch_controls.hpp),
/// the parts JK lays out: sticks and buttons, in the screen's pixels
struct TouchControls {
  enum class Mode : uint8_t { GAMEPAD, CUSTOM, POINTER };
  struct Stick {
    int16_t x0{0}, y0{0}, x1{0}, y1{0};
    int16_t radius{100};
    const char *label{nullptr};
    int16_t rest_x{0}, rest_y{0};
    enum class Role : uint8_t { OTHER, MOVE, LOOK };
    Role role{Role::OTHER};
  };
  static constexpr int8_t MENU = -2;
  struct Button {
    int16_t x{0}, y{0};
    int16_t r{50};
    const char *label{nullptr};
    int8_t gamepad_button{-1};
    int16_t hit_r{0};
  };
  static constexpr size_t MAX_STICKS = 2;
  static constexpr size_t MAX_BUTTONS = 16;
  Mode mode{Mode::GAMEPAD};
  size_t num_sticks{0};
  std::array<Stick, MAX_STICKS> sticks{};
  size_t num_buttons{0};
  std::array<Button, MAX_BUTTONS> buttons{};
};

struct TouchControlsState {
  struct Stick {
    bool active{false};
    float x{0.0f}, y{0.0f};
  };
  std::array<Stick, TouchControls::MAX_STICKS> sticks{};
  uint32_t buttons{0};
};

/// The firmware's GamepadDetail: the USB pad's shoulders, triggers and hat
struct GamepadDetail {
  bool l1{false};
  bool r1{false};
  bool has_triggers{false};
  bool dpad_known{false};
  bool dpad_up{false};
  bool dpad_down{false};
  bool dpad_left{false};
  bool dpad_right{false};
};

struct VirtualGamepad {};

class Tab5Emu {
public:
  static Tab5Emu &get() {
    static Tab5Emu emu;
    return emu;
  }

  // -- the game's memory: its engine heap is the core's scratch block --
  void set_scratch(uint8_t *block, size_t bytes) {
    scratch_ = block;
    scratch_size_ = block ? bytes : 0;
  }
  uint8_t *rom_arena(size_t bytes) const { return bytes <= scratch_size_ ? scratch_ : nullptr; }
  size_t rom_arena_size() const { return scratch_size_; }
  static constexpr size_t SMALL_OBJECT_SLAB_BYTES = 2 * 1024 * 1024;
  /// (the firmware's is reserved at boot; a core takes its pool from the heap)
  uint8_t *small_object_slab() const { return nullptr; }

  // -- the screen --
  static size_t lcd_width() { return emu::sdk::video::screen().width; }
  static size_t lcd_height() { return emu::sdk::video::screen().height; }

  // -- video --
  void native_size(size_t w, size_t h, int pitch = -1) {
    frame_w_ = w;
    frame_h_ = h;
    emu::sdk::video::native_size(w, h, pitch);
  }
  void overlay_size(size_t w, size_t h, int pitch = -1) { emu::sdk::video::overlay_size(w, h, pitch); }
  void palette(const uint16_t *pal, size_t count = 256) { emu::sdk::video::palette(pal, count); }
  void push_frame(const void *frame, const void *overlay = nullptr, size_t row_begin = 0, size_t row_end = 0) {
    if (overlay) {
      emu::sdk::video::push_frame_overlay(frame, overlay, row_begin, row_end);
    } else {
      emu::sdk::video::push_frame(frame);
    }
  }
  void wait_frame() { emu::sdk::video::wait_frame(1000000); }
  struct VideoStats {
    uint64_t convert_us{0};
    uint64_t blit_us{0};
    uint32_t frames{0};
    uint32_t tiles{0};
  };
  /// (the firmware's video task's own timing: not a core's to see)
  VideoStats video_stats(bool = true) { return {}; }

  // -- audio --
  size_t play_audio(const uint8_t *data, size_t bytes) { return BoxEmu::get().play_audio(data, bytes); }
  void audio_sample_rate(uint32_t hz) {
    rate_ = hz;
    BoxEmu::get().audio_sample_rate(hz);
  }
  uint32_t audio_sample_rate() const { return rate_; }
  void audio_max_wait_ms(int ms) { BoxEmu::get().audio_max_wait_ms(ms); }

  // -- input --
  GamepadState touch_gamepad_state() const { return to_state(emu::sdk::input::touch_buttons()); }
  GamepadState usb_gamepad_state() const { return to_state(emu::sdk::input::pad_buttons()); }
  GamepadDetail gamepad_detail() const {
    const auto p = emu::sdk::input::pad();
    GamepadDetail d;
    d.l1 = p.shoulders & 1;
    d.r1 = p.shoulders & 2;
    d.has_triggers = p.flags & emu::sdk::input::kTriggers;
    d.dpad_known = p.flags & emu::sdk::input::kHat;
    d.dpad_up = p.hat & 1;
    d.dpad_down = p.hat & 2;
    d.dpad_left = p.hat & 4;
    d.dpad_right = p.hat & 8;
    return d;
  }
  BoxEmu::GamepadAxes gamepad_axes() const { return BoxEmu::get().gamepad_axes(); }
  bool usb_gamepad_present() const { return emu::sdk::input::devices() & emu::sdk::input::kSticks; }
  bool usb_keyboard_present() const { return emu::sdk::input::devices() & emu::sdk::input::kKeyboard; }
  bool usb_mouse_present() const { return emu::sdk::input::devices() & emu::sdk::input::kMouse; }
  struct KeyboardState {
    uint8_t keys[32];
  };
  KeyboardState keyboard_state() const {
    KeyboardState k;
    const auto kb = emu::sdk::input::keyboard();
    memcpy(k.keys, kb.keys, sizeof k.keys);
    return k;
  }
  struct MouseState {
    int dx{0};
    int dy{0};
    int wheel{0};
    uint8_t buttons{0};
  };
  /// The buttons, and the motion not taken yet
  MouseState mouse_state() {
    emu::sdk::sync::critical_enter(&mouse_lock_);
    gather_mouse();
    const MouseState m = mouse_;
    emu::sdk::sync::critical_exit(&mouse_lock_);
    return m;
  }
  MouseState take_mouse_motion() {
    emu::sdk::sync::critical_enter(&mouse_lock_);
    gather_mouse();
    const MouseState m = mouse_;
    mouse_.dx = mouse_.dy = mouse_.wheel = 0;
    emu::sdk::sync::critical_exit(&mouse_lock_);
    return m;
  }
  /// A finger, in the screen's pixels as the firmware's touchpad_data()
  /// reports it: the SDK gives it in the frame's, mapped back here as the
  /// frame fits the screen (what JK's menus assume)
  struct TouchpadData {
    uint8_t num_touch_points{0};
    uint16_t x{0}, y{0};
  };
  TouchpadData touchpad_data() const {
    const auto t = emu::sdk::input::touch(false);
    TouchpadData d;
    d.num_touch_points = t.fingers;
    const auto scr = emu::sdk::video::screen();
    if (!t.fingers || !frame_w_ || !frame_h_ || !scr.width) {
      return d;
    }
    const float s = std::fmin(static_cast<float>(scr.width) / frame_w_, static_cast<float>(scr.height) / frame_h_);
    d.x = static_cast<uint16_t>((scr.width - frame_w_ * s) / 2 + (t.x + 0.5f) * s);
    d.y = static_cast<uint16_t>((scr.height - frame_h_ * s) / 2 + (t.y + 0.5f) * s);
    return d;
  }

  // -- touch controls: the core's layouts --
  void set_touch_controls(const TouchControls &c) {
    emu::sdk::input::TouchLayout t{};
    t.size = sizeof t;
    t.num_sticks = static_cast<uint8_t>(c.num_sticks < 2 ? c.num_sticks : 2);
    for (size_t i = 0; i < t.num_sticks; i++) {
      const auto &s = c.sticks[i];
      t.sticks[i] = {s.x0, s.y0, s.x1, s.y1, s.radius, s.rest_x, s.rest_y, static_cast<uint8_t>(s.role), 0, s.label};
    }
    t.num_buttons = static_cast<uint8_t>(c.num_buttons < 16 ? c.num_buttons : 16);
    for (size_t i = 0; i < t.num_buttons; i++) {
      const auto &b = c.buttons[i];
      t.buttons[i] = {b.x, b.y, b.r, b.hit_r, static_cast<int8_t>(b.gamepad_button == TouchControls::MENU ? emu::sdk::input::kTouchMenu : -1), {}, b.label};
    }
    emu::sdk::input::set_touch_layout(t);
    set_touch_controls_mode(c.mode);
  }
  void set_touch_controls_mode(TouchControls::Mode mode) {
    if (mode == mode_) {
      return;
    }
    mode_ = mode;
    emu::sdk::input::set_touch_mode(mode == TouchControls::Mode::CUSTOM    ? emu::sdk::input::TouchMode::Custom
                                    : mode == TouchControls::Mode::POINTER ? emu::sdk::input::TouchMode::Pointer
                                                                           : emu::sdk::input::TouchMode::Gamepad);
  }
  TouchControls::Mode touch_controls_mode() const { return mode_; }
  TouchControlsState touch_controls_state() const {
    const auto c = emu::sdk::input::touch_controls();
    TouchControlsState s;
    for (size_t i = 0; i < TouchControls::MAX_STICKS; i++) {
      s.sticks[i].active = c.sticks[i].active;
      s.sticks[i].x = c.sticks[i].x / 32767.0f;
      s.sticks[i].y = c.sticks[i].y / 32767.0f;
    }
    s.buttons = c.buttons;
    return s;
  }
  int touch_look_percent() const { return static_cast<int>(emu::sdk::input::touch_look_percent()); }
  /// (the firmware puts its own touch gamepad back when the game ends)
  void set_touch_gamepad(const VirtualGamepad &) { set_touch_controls_mode(TouchControls::Mode::GAMEPAD); }

private:
  static GamepadState to_state(emu::sdk::Buttons b) {
    GamepadState s;
    s.buttons = static_cast<uint16_t>(b.bits);
    return s;
  }
  void gather_mouse() {
    const auto m = emu::sdk::input::take_mouse();
    mouse_.dx += m.dx;
    mouse_.dy += m.dy;
    mouse_.wheel += m.wheel;
    mouse_.buttons = m.buttons;
  }

  uint8_t *scratch_{nullptr};
  size_t scratch_size_{0};
  size_t frame_w_{0}, frame_h_{0};
  uint32_t rate_{22050};
  TouchControls::Mode mode_{TouchControls::Mode::GAMEPAD};
  MouseState mouse_{};
  emu::sdk::sync::Spinlock mouse_lock_ = emu::sdk::sync::kSpinlockFree;
};
