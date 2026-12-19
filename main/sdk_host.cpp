// The emulator SDK's firmware services (emu/sdk.hpp: what a core file calls)
// that are the board's: video, audio, input, stats, the scratch pool,
// host::unlocked (emu-sdk's host/services.cpp has the rest)
// on the Tab5, and their export table (emu-sdk's cmake/emu_host.cmake).
// Plain forwarding to the firmware's own APIs: none of their types reach a
// core, so they can change freely.
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "emu/sdk.hpp"
#include "shared_memory.h"
#include "statistics.hpp"
#include "tab5-emu.hpp"

// the frames the running core has run: it reports each one's time
// (stats::frame_time), and SdkCart::game_frames() gives the count to the link
std::atomic<uint32_t> g_sdk_core_frames{0};
// (1.11) the picture size the core asked the display settings to scale
// (width << 16 | height; 0: CoreInfo's), and whether it laid out touch
// controls of its own: SdkCart applies the one and drops the other
std::atomic<uint32_t> g_sdk_display_size{0};
std::atomic<bool> g_sdk_touch_layout{false};

namespace emu::sdk {
inline namespace v1 {

namespace video {
// (1.9) a rectangle filled on the PPA (its clients set up on first use)
bool fill16(void *base, uint32_t stride, uint32_t rows, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
            uint16_t color) noexcept {
  auto &emu = Tab5Emu::get();
  return emu.fill16_ready() && emu.fill16(base, stride, rows, x, y, w, h, color);
}
uint8_t *frame_buffer(uint32_t index) noexcept {
  auto &emu = Tab5Emu::get();
  return index == 0 ? emu.frame_buffer0() : index == 1 ? emu.frame_buffer1() : nullptr;
}
// (the core's frame: touch() maps fingers into it)
static std::atomic<uint32_t> s_frame_width{320}, s_frame_height{240};
void native_size(uint32_t width, uint32_t height, int32_t pitch) noexcept {
  s_frame_width = width;
  s_frame_height = height;
  Tab5Emu::get().native_size(width, height, pitch);
}
void palette(const uint16_t *rgb565, uint32_t count) noexcept { Tab5Emu::get().palette(rgb565, count); }
void push_frame(const void *frame) noexcept { Tab5Emu::get().push_frame(frame); }
bool frame_slot_free() noexcept { return Tab5Emu::get().frame_slot_free(); }
bool frame_in_use(const void *frame) noexcept { return Tab5Emu::get().frame_in_use(frame); }
// (1.11) the screen, the display size hint, the HUD layer
Screen screen() noexcept {
  return {static_cast<uint16_t>(Tab5Emu::lcd_width()), static_cast<uint16_t>(Tab5Emu::lcd_height())};
}
void display_size(uint32_t width, uint32_t height) noexcept {
  g_sdk_display_size = width && height ? (width & 0xFFFF) << 16 | (height & 0xFFFF) : 0;
}
void overlay_size(uint32_t width, uint32_t height, int32_t pitch) noexcept {
  Tab5Emu::get().overlay_size(width, height, pitch);
}
void push_frame_overlay(const void *frame, const void *overlay, uint32_t row_begin, uint32_t row_end) noexcept {
  Tab5Emu::get().push_frame(frame, overlay, row_begin, row_end);
}
bool wait_frame(uint32_t timeout_us) noexcept {
  auto &emu = Tab5Emu::get();
  emu.wait_frame(timeout_us < 1000 ? 1 : timeout_us / 1000);
  return emu.frame_slot_free();
}
} // namespace video

namespace audio {
void sample_rate(uint32_t hz) noexcept { Tab5Emu::get().audio_sample_rate(hz); }
uint32_t play(const int16_t *stereo, uint32_t frames) noexcept {
  constexpr size_t frame_bytes = 2 * sizeof(int16_t);
  return Tab5Emu::get().play_audio(reinterpret_cast<const uint8_t *>(stereo), frames * frame_bytes) / frame_bytes;
}
bool muted() noexcept { return Tab5Emu::get().is_muted(); }
} // namespace audio

namespace input {
namespace {
Buttons to_buttons(const GamepadState &s) {
  uint32_t b = 0;
  const auto set = [&](bool pressed, Button button) {
    if (pressed) {
      b |= static_cast<uint32_t>(button);
    }
  };
  set(s.a, Button::A);
  set(s.b, Button::B);
  set(s.x, Button::X);
  set(s.y, Button::Y);
  set(s.select, Button::Select);
  set(s.start, Button::Start);
  set(s.up, Button::Up);
  set(s.down, Button::Down);
  set(s.left, Button::Left);
  set(s.right, Button::Right);
  set(s.l, Button::L);
  set(s.r, Button::R);
  set(s.l2, Button::L2);
  set(s.r2, Button::R2);
  return {b};
}
} // namespace
Buttons buttons() noexcept { return to_buttons(Tab5Emu::get().gamepad_state()); }
// (1.4: what was pressed since the last call too, latched where the inputs
// arrive)
Buttons buttons_latched() noexcept { return to_buttons(Tab5Emu::get().gamepad_state_latched()); }
// (1.5: a finger as a pointer, in the core's frame)
Touch touch(bool skip_gamepad) noexcept {
  auto &emu = Tab5Emu::get();
  const auto finger = emu.touch_pointer(skip_gamepad);
  if (finger.fingers == 0) {
    return {};
  }
  const auto [x, y] = emu.screen_to_frame(finger.x, finger.y, static_cast<int>(video::s_frame_width.load()),
                                          static_cast<int>(video::s_frame_height.load()));
  return {finger.fingers, 0, static_cast<int16_t>(x), static_cast<int16_t>(y)};
}
Buttons touch_buttons() noexcept { return to_buttons(Tab5Emu::get().touch_gamepad_state()); }
void touch_pointer_only(bool on) noexcept {
  Tab5Emu::get().set_touch_controls_mode(on ? ::TouchControls::Mode::POINTER : ::TouchControls::Mode::GAMEPAD);
}
// (1.8: the USB host's keyboards, mice and gamepads' sticks)
uint32_t devices() noexcept {
  const auto &emu = Tab5Emu::get();
  return (emu.usb_keyboard_present() ? kKeyboard : 0u) | (emu.usb_mouse_present() ? kMouse : 0u) |
         (emu.usb_gamepad_present() ? kSticks : 0u);
}
Keyboard keyboard() noexcept {
  const auto k = Tab5Emu::get().keyboard_state();
  Keyboard out;
  static_assert(sizeof out.keys == sizeof k.keys);
  memcpy(out.keys, k.keys, sizeof out.keys);
  return out;
}
Mouse take_mouse() noexcept {
  const auto m = Tab5Emu::get().take_mouse_motion();
  const auto clamp16 = [](int v) { return static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v); };
  return {clamp16(m.dx), clamp16(m.dy), clamp16(m.wheel), m.buttons, 0};
}
Sticks sticks() noexcept {
  const auto a = Tab5Emu::get().gamepad_axes();
  return {a.lx, a.ly, a.rx, a.ry};
}
// (1.11: the USB pad's own buttons and detail, the core's touch layouts)
Buttons pad_buttons() noexcept {
  auto &emu = Tab5Emu::get();
  auto state = emu.usb_gamepad_state();
  state.buttons |= emu.remote_buttons(); // emulink's presses: a gamepad's
  return to_buttons(state);
}
Pad pad() noexcept {
  const auto d = Tab5Emu::get().gamepad_detail();
  Pad p{};
  p.flags = static_cast<uint8_t>((d.dpad_known ? kHat : 0) | (d.has_triggers ? kTriggers : 0));
  p.hat = static_cast<uint8_t>((d.dpad_up ? 1 : 0) | (d.dpad_down ? 2 : 0) | (d.dpad_left ? 4 : 0) |
                               (d.dpad_right ? 8 : 0));
  p.shoulders = static_cast<uint8_t>((d.l1 ? 1 : 0) | (d.r1 ? 2 : 0));
  return p;
}
void set_touch_layout(const TouchLayout &layout) noexcept {
  auto &emu = Tab5Emu::get();
  ::TouchControls t{};
  t.mode = emu.touch_controls_mode();
  const auto sticks = layout.num_sticks < 2 ? layout.num_sticks : 2;
  t.num_sticks = sticks;
  for (size_t i = 0; i < sticks; i++) {
    const auto &s = layout.sticks[i];
    auto &d = t.sticks[i];
    d.x0 = s.x0;
    d.y0 = s.y0;
    d.x1 = s.x1;
    d.y1 = s.y1;
    d.radius = s.radius;
    d.label = s.label;
    d.rest_x = s.rest_x;
    d.rest_y = s.rest_y;
    d.role = s.role == kStickMove   ? ::TouchControls::Stick::Role::MOVE
             : s.role == kStickLook ? ::TouchControls::Stick::Role::LOOK
                                    : ::TouchControls::Stick::Role::OTHER;
  }
  const auto buttons = layout.num_buttons < ::TouchControls::MAX_BUTTONS ? layout.num_buttons : ::TouchControls::MAX_BUTTONS;
  t.num_buttons = buttons;
  for (size_t i = 0; i < buttons; i++) {
    const auto &b = layout.buttons[i];
    auto &d = t.buttons[i];
    d.x = b.x;
    d.y = b.y;
    d.r = b.r;
    d.label = b.label;
    d.gamepad_button = b.action == kTouchMenu ? ::TouchControls::MENU : -1;
    d.hit_r = b.hit_r;
  }
  g_sdk_touch_layout = true;
  emu.set_touch_controls(t);
}
void set_touch_mode(TouchMode mode) noexcept {
  Tab5Emu::get().set_touch_controls_mode(mode == TouchMode::Custom    ? ::TouchControls::Mode::CUSTOM
                                         : mode == TouchMode::Pointer ? ::TouchControls::Mode::POINTER
                                                                      : ::TouchControls::Mode::GAMEPAD);
}
TouchControls touch_controls() noexcept {
  const auto s = Tab5Emu::get().touch_controls_state();
  TouchControls out{};
  const auto axis = [](float v) { return static_cast<int16_t>((v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v) * 32767.0f); };
  for (size_t i = 0; i < 2; i++) {
    out.sticks[i].active = s.sticks[i].active ? 1 : 0;
    out.sticks[i].x = axis(s.sticks[i].x);
    out.sticks[i].y = axis(s.sticks[i].y);
  }
  out.buttons = s.buttons;
  return out;
}
uint32_t touch_look_percent() noexcept { return static_cast<uint32_t>(Tab5Emu::get().touch_look_percent()); }
} // namespace input


namespace memory {
void *pool_alloc(size_t bytes) noexcept { return shared_malloc(bytes); }
void pool_clear() noexcept { shared_mem_clear(); }
size_t pool_used() noexcept { return shared_num_bytes_allocated(); }
} // namespace memory

namespace stats {
void frame_time(uint64_t us) noexcept {
  update_frame_time(us);
  g_sdk_core_frames.fetch_add(1, std::memory_order_relaxed);
}
void reset() noexcept { reset_frame_time(); }
} // namespace stats


namespace host {
void unlocked(bool unlocked) noexcept { Tab5Emu::get().unlocked(unlocked); }
} // namespace host

} // namespace v1
} // namespace emu::sdk
