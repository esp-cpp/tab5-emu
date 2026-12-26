#include "tab5-emu.hpp"
#include <esp_cache.h>

#include "esp_attr.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include <esp_cache.h>
#include <esp_cpu.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp_private/esp_cache_private.h>

#include "statistics.hpp"

using namespace std::chrono_literals;

// The LVGL rotation that makes the (portrait-native, 720x1280) panel a
// 1280x720 landscape screen. Flip to 270 if the image is upside down for the
// way you hold the Tab5.
static constexpr lv_display_rotation_t LANDSCAPE_ROTATION = LV_DISPLAY_ROTATION_90;

Tab5Emu::Tab5Emu()
    : espp::BaseComponent("Tab5Emu", espp::Logger::Verbosity::INFO) {
  usb_msc_restore_console();
}

/////////////////////////////////////////////////////////////////////////////
// Board
/////////////////////////////////////////////////////////////////////////////

bool Tab5Emu::initialize_tab5() {
  auto &bsp = Bsp::get();
  if (!bsp.initialize_io_expanders()) {
    logger_.error("Failed to initialize IO expanders");
    return false;
  }
  // every LVGL flush is rotated (landscape), so it goes through the PPA and
  // the DPI panel's DMA2D copies would never run: leave them off (~3 KB of
  // internal DMA-capable RAM)
  if (!bsp.initialize_lcd(Bsp::LcdConfig{.dma2d_enabled = false})) {
    logger_.error("Failed to initialize LCD");
    return false;
  }
  // a twentieth of the screen per LVGL draw buffer (double buffered): they stay
  // allocated while a game runs, for the pause menu. With the launcher's
  // backdrop in 64 px tiles (emu-ui Metrics::pattern_px) a scroll redraws in
  // ~41 ms with these against ~37 ms with tenths, and every game keeps the
  // other 184 KB of PSRAM.
  static constexpr size_t pixel_buffer_size = Bsp::display_width() * Bsp::display_height() / 20;
  if (!bsp.initialize_display(pixel_buffer_size)) {
    logger_.error("Failed to initialize display");
    return false;
  }
  // make the LVGL screen landscape; the BSP's flush rotates via the PPA
  lv_display_set_rotation(lv_display_get_default(), LANDSCAPE_ROTATION);

  if (!bsp.initialize_touch(std::bind_front(&Tab5Emu::on_touch, this))) {
    logger_.error("Failed to initialize touch");
    return false;
  }
  // the BOOT button requests the in-game menu
  if (!bsp.initialize_button([this](const espp::Interrupt::Event &event) {
        if (event.active) {
          menu_requested_ = true;
          espp::EventManager::get().publish(menu_button_topic, {});
        }
      })) {
    logger_.warn("Failed to initialize the BOOT button");
  }
  bsp.brightness(75.0f);
  return true;
}

/////////////////////////////////////////////////////////////////////////////
// SD card
/////////////////////////////////////////////////////////////////////////////

bool Tab5Emu::initialize_sdcard() {
  auto &bsp = Bsp::get();
  if (!bsp.initialize_sdcard(Bsp::SdCardConfig{.format_if_mount_failed = false,
                                               .max_files = 16,
                                               .allocation_unit_size = 16 * 1024})) {
    return false;
  }
  sdcard_ = bsp.sdcard();
  // A read into a buffer that is not cache-line aligned (most of the games'
  // own) goes through a bounce buffer, which the driver otherwise mallocs
  // from DMA-capable internal RAM on every call, one sector at a time. That
  // RAM is the scarcest there is with the USB device up (a failed bounce
  // allocation is a failed read), and the P4's SDMMC can DMA to PSRAM: give
  // it a permanent PSRAM one, used 16 KB per command.
  if (sdcard_) {
    constexpr size_t bounce_bytes = 16 * 1024;
    void *bounce = heap_caps_calloc(1, bounce_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_CACHE_ALIGNED);
    // the driver sizes its transfers (and cache syncs) by the allocated size,
    // which has to be whole cache lines too
    size_t line = 0;
    esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &line);
    if (bounce && line && (heap_caps_get_allocated_size(bounce) % line || (uintptr_t)bounce % line)) {
      logger_.warn("The SD card's bounce buffer at {} ({} B) is not cache-line aligned", bounce,
                   heap_caps_get_allocated_size(bounce));
      heap_caps_free(bounce);
      bounce = nullptr;
    }
    if (bounce) {
      sdcard_->host.dma_aligned_buffer = bounce;
      sdcard_->host.unaligned_multi_block_rw_max_chunk_size = bounce_bytes / 512;
      logger_.info("SD card: {} KB bounce buffer in PSRAM", bounce_bytes / 1024);
    } else {
      logger_.warn("No PSRAM for the SD card's {} byte bounce buffer", bounce_bytes);
    }
  }
  uint32_t size_mb = 0, free_mb = 0;
  if (bsp.get_sd_card_info(&size_mb, &free_mb)) {
    logger_.info("SD card: {} MB total, {} MB free", size_mb, free_mb);
  }
  return sdcard_ != nullptr;
}

sdmmc_card_t *Tab5Emu::sdcard() const { return sdcard_; }

/////////////////////////////////////////////////////////////////////////////
// Memory
/////////////////////////////////////////////////////////////////////////////

// the ROM the cart copied in, for nofrendo (shared with esp-box-emu)
extern "C" uint8_t *osd_getromdata() { return Tab5Emu::get().romdata(); }

size_t Tab5Emu::copy_file_to_romdata(const std::string &filename) {
  std::ifstream file(filename, std::ios::binary | std::ios::ate);
  if (!file.is_open()) {
    logger_.error("Could not open {}", filename);
    return 0;
  }
  size_t size = file.tellg();
  file.seekg(0);
  free_romdata();
  romdata_ = static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!romdata_ && rom_arena_ && size <= ROM_ARENA_BYTES) {
    // the heap is fragmented (a JK session leaves it that way): the
    // contiguous arena serves as the ROM buffer instead
    logger_.warn("No contiguous PSRAM block of {} bytes; using the ROM arena for {}", size, filename);
    romdata_ = rom_arena_;
    romdata_in_arena_ = true;
  }
  if (!romdata_) {
    logger_.error("Could not allocate {} bytes for {}", size, filename);
    return 0;
  }
  file.read(reinterpret_cast<char *>(romdata_), size);
  romdata_size_ = size;
  return size;
}

bool Tab5Emu::reserve_romdata(size_t bytes, bool arena_first) {
  free_romdata();
  const bool arena_fits = rom_arena_ && bytes <= ROM_ARENA_BYTES;
  if (!(arena_first && arena_fits)) {
    romdata_ = static_cast<uint8_t *>(heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  if (!romdata_ && arena_fits) {
    if (!arena_first) {
      logger_.warn("No contiguous PSRAM block of {} bytes; using the ROM arena", bytes);
    }
    romdata_ = rom_arena_;
    romdata_in_arena_ = true;
    memset(romdata_, 0, bytes);
  }
  if (!romdata_) {
    logger_.error("Could not allocate a {} byte block", bytes);
    return false;
  }
  romdata_size_ = bytes;
  return true;
}

void Tab5Emu::free_romdata() {
  if (romdata_ && romdata_in_arena_) {
    romdata_in_arena_ = false;
    romdata_ = nullptr;
    romdata_size_ = 0;
    return;
  }
  if (romdata_) {
    heap_caps_free(romdata_);
    romdata_ = nullptr;
    romdata_size_ = 0;
  }
}

/////////////////////////////////////////////////////////////////////////////
// Audio
/////////////////////////////////////////////////////////////////////////////

bool Tab5Emu::initialize_audio() {
  auto &bsp = Bsp::get();
  // playback only, at the DAC's fixed rate (play_audio() resamples): no
  // microphones, so no RX DMA ring or recording task in internal RAM
  auto config = Bsp::default_audio_config();
  config.sample_rate = 48000;
  config.recording_enabled = false;
  // (its stream and stack in PSRAM: only the DMA ring needs internal RAM)
  config.playback_buffer_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  config.playback_task_config.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  if (!bsp.initialize_audio(config)) {
    return false;
  }
  bsp.mute(false);
  bsp.volume(60.0f);
  return true;
}

void Tab5Emu::audio_sample_rate(uint32_t rate, bool log) {
  if (rate == 0) {
    return;
  }
  if (rate != audio_source_rate_ && log) {
    logger_.info("audio source rate {} Hz (DAC {} Hz{})", rate, audio_hardware_rate(),
                 rate == audio_hardware_rate() ? "" : ", resampling");
  }
  // a small trim keeps the resampler's phase (no click); a new source resets it
  const bool big_change = audio_source_rate_ == 0 || rate > audio_source_rate_ + audio_source_rate_ / 4 ||
                          rate + audio_source_rate_ / 4 < audio_source_rate_;
  audio_source_rate_ = rate;
  if (big_change) {
    audio_phase_ = 0;
    audio_last_[0] = audio_last_[1] = 0;
  }
}

// Queue 16-bit stereo PCM at audio_sample_rate(): resampled to the DAC rate
// when they differ, and paced (short waits for queue space) so a producer
// that runs slightly ahead of the DAC is held back instead of dropping
// audio. Returns the number of *source* bytes consumed.
size_t Tab5Emu::play_audio(const uint8_t *data, size_t size) {
  auto &bsp = Bsp::get();
  const uint32_t hw = audio_hardware_rate();
  const uint8_t *out = data;
  size_t out_size = size;
  if (audio_source_rate_ != hw && hw != 0) {
    // linear resampler, 16.16 phase carried across calls
    const size_t in_frames = size / 4;
    const auto *in = reinterpret_cast<const int16_t *>(data);
    const uint32_t step = static_cast<uint32_t>((static_cast<uint64_t>(audio_source_rate_) << 16) / hw);
    const size_t max_out = (static_cast<uint64_t>(in_frames + 1) << 16) / step + 2;
    audio_resample_buf_.resize(max_out * 4);
    auto *o = reinterpret_cast<int16_t *>(audio_resample_buf_.data());
    size_t n = 0;
    uint32_t pos = audio_phase_; // position relative to audio_last_ (frame -1) at 0x10000 = in[0]
    // source frames: index -1 = audio_last_, 0..in_frames-1 = in
    auto src = [&](int idx, int ch) -> int32_t { return idx < 0 ? audio_last_[ch] : in[2 * idx + ch]; };
    while (true) {
      const int idx = static_cast<int>(pos >> 16) - 1; // frame a
      if (idx + 1 >= static_cast<int>(in_frames)) {
        break;
      }
      const int32_t frac = pos & 0xFFFF;
      for (int ch = 0; ch < 2; ch++) {
        const int32_t a = src(idx, ch), b = src(idx + 1, ch);
        o[2 * n + ch] = static_cast<int16_t>((a * (0x10000 - frac) + b * frac) >> 16);
      }
      n++;
      pos += step;
    }
    if (in_frames) {
      audio_last_[0] = in[2 * (in_frames - 1)];
      audio_last_[1] = in[2 * (in_frames - 1) + 1];
    }
    // keep the phase relative to the new "last" frame
    audio_phase_ = pos - (static_cast<uint32_t>(in_frames) << 16);
    out = audio_resample_buf_.data();
    out_size = n * 4;
  }
  // paced send
  size_t sent = 0;
  const auto t0 = esp_timer_get_time();
  while (sent < out_size) {
    sent += bsp.play_audio(out + sent, out_size - sent);
    if (sent >= out_size) {
      break;
    }
    if (audio_max_wait_ms_ == 0 || unlocked_ || (esp_timer_get_time() - t0) / 1000 >= audio_max_wait_ms_) {
      break;
    }
    audio_waits_++;
    vTaskDelay(1);
  }
  audio_bytes_sent_ += sent;
  audio_bytes_dropped_ += out_size - sent;
  const auto now = esp_timer_get_time();
  if (now - audio_last_report_us_ > 30'000'000) {
    // (debug only: this runs on the game's audio task, whose stack can be
    // small -- Doom's is 2 KB -- and formatting the line overflowed it)
    if (audio_last_report_us_ != 0) {
      logger_.debug("audio: sent {} KB, dropped {} B, waited {} times ({} -> {} Hz)", audio_bytes_sent_ / 1024,
                   audio_bytes_dropped_, audio_waits_, audio_source_rate_, hw);
    }
    audio_bytes_sent_ = audio_bytes_dropped_ = audio_waits_ = 0;
    audio_last_report_us_ = now;
  }
  // report source bytes consumed: everything when nothing was dropped
  return sent >= out_size ? size : (size * sent) / std::max<size_t>(1, out_size);
}

void Tab5Emu::mute(bool v) {
  Bsp::get().mute(v);
  espp::EventManager::get().publish(volume_changed_topic, {});
}

void Tab5Emu::volume(float volume) {
  Bsp::get().volume(volume);
  espp::EventManager::get().publish(volume_changed_topic, {});
}

/////////////////////////////////////////////////////////////////////////////
// Battery
/////////////////////////////////////////////////////////////////////////////

bool Tab5Emu::initialize_battery() {
  auto &bsp = Bsp::get();
  if (!bsp.initialize_battery_monitoring()) {
    return false;
  }
  // Charge only while a pack is in the bay: the first reading decides, then
  // the battery task follows the bay (see battery_task_callback)
  battery_charging_ = bsp.read_battery_status().is_present;
  bsp.set_charging_enabled(battery_charging_);
  logger_.info("battery: charging {} at boot", battery_charging_ ? "on" : "off (the bay is empty)");
  // The BSP reads the INA226 only in read_battery_status(); battery_status()
  // returns its cache. Keep that fresh and tell the launcher's status bar
  // (battery_topic, see Gui::on_battery) when what it shows changes. A small
  // task with its stack in PSRAM: it only does I2C reads and a publish.
  if (!battery_task_) {
    using namespace std::placeholders;
    battery_task_ = espp::Task::make_unique({
        .callback = std::bind(&Tab5Emu::battery_task_callback, this, _1, _2, _3),
        .task_config = {.name = "battery",
                        .stack_size_bytes = 4 * 1024,
                        .priority = 1,
                        .stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT},
    });
    battery_task_->start();
  }
  return true;
}

bool Tab5Emu::battery_task_callback(std::mutex &m, std::condition_variable &cv, bool &task_notified) {
  const auto status = Bsp::get().read_battery_status();
  // Charge only with a pack in the bay. Charging an empty bay, the IP2326
  // keeps retrying: its output pulses up to the 8.4 V charge voltage and back
  // down (read as a full pack, then an empty one, so the status bar flipped
  // between 100% and 0%), and each retry pops on the speaker (see the BSP's
  // BatteryStatus::is_present). With the charger off an empty bay reads its
  // open-circuit ~2 V, and a pack reads its own voltage.
  if (status.is_present != battery_charging_) {
    battery_charging_ = status.is_present;
    Bsp::get().set_charging_enabled(battery_charging_);
    logger_.info("battery: charging {}", battery_charging_ ? "on (a pack is in the bay)" : "off (the bay is empty)");
  }
  const int percent = status.is_present ? static_cast<int>(std::lround(status.charge_percent)) : -1;
  const bool charging = status.is_present && status.is_charging;
  if (percent != battery_shown_percent_ || charging != battery_shown_charging_) {
    battery_shown_percent_ = percent;
    battery_shown_charging_ = charging;
    if (status.is_present) {
      logger_.info("battery: {}%{} ({:.2f} V, {:.0f} mA)", percent, charging ? ", charging" : "", status.voltage_v,
                   status.current_ma);
    } else {
      logger_.info("battery: none in the bay ({:.2f} V)", status.voltage_v);
    }
    espp::EventManager::get().publish(battery_topic, {});
  }
  std::unique_lock<std::mutex> lk(m);
  cv.wait_for(lk, std::chrono::seconds(2), [&task_notified] { return task_notified; });
  task_notified = false;
  return false; // keep running
}

/////////////////////////////////////////////////////////////////////////////
// Input
/////////////////////////////////////////////////////////////////////////////

bool Tab5Emu::initialize_input() {
  // Touch is initialized with the board (USB HID is separate, see
  // usb_hid.cpp). The BSP's touchpad driver also registers a "home button"
  // input device that the Tab5 has no button for; LVGL 9 warns on every
  // read of a button device without a point table, so give it one.
  static const lv_point_t no_button_points[] = {{0, 0}};
  for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev)) {
    if (lv_indev_get_type(indev) == LV_INDEV_TYPE_BUTTON) {
      lv_indev_set_button_points(indev, no_button_points);
    }
  }
  // gamepad / keyboard navigation of the LVGL menus
  keypad_indev_ = lv_indev_create();
  if (keypad_indev_) {
    lv_indev_set_type(keypad_indev_, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(keypad_indev_, &Tab5Emu::keypad_read);
    lv_indev_set_user_data(keypad_indev_, this);
  }
  // the USB link's test control's finger (emulink tap / touch / drag)
  remote_pointer_indev_ = lv_indev_create();
  if (remote_pointer_indev_) {
    lv_indev_set_type(remote_pointer_indev_, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(remote_pointer_indev_, &Tab5Emu::remote_pointer_read);
    lv_indev_set_user_data(remote_pointer_indev_, this);
  }
  return true;
}

void Tab5Emu::keypad_read(lv_indev_t *indev, lv_indev_data_t *data) {
  auto *self = static_cast<Tab5Emu *>(lv_indev_get_user_data(indev));
  GamepadState st{};
  if (self->usb_gamepad_present()) {
    std::lock_guard<std::mutex> lk(self->hid_mutex_);
    st.buttons = self->usb_gamepad_.buttons;
  }
  // the USB link's test control (emulink press)
  st.buttons |= self->remote_buttons_.load(std::memory_order_relaxed);
  if (self->usb_keyboard_present()) {
    const auto kb = self->keyboard_state();
    auto key = [&](int usage) { return (kb.keys[usage >> 3] >> (usage & 7)) & 1; };
    st.up |= key(82);
    st.down |= key(81);
    st.left |= key(80);
    st.right |= key(79);
    st.a |= key(40) | key(88) | key(44); // enter, keypad enter, space
    st.b |= key(41);                     // escape
    st.x |= key(9);                      // f: the launcher's console filter
  }
  // left / right adjust a focused slider or dropdown, otherwise move focus
  bool horizontal_widget = false, all_keys = false;
  if (auto *group = lv_indev_get_group(indev)) {
    if (auto *focused = lv_group_get_focused(group)) {
      // (an object flagged LV_OBJ_FLAG_USER_1 takes every arrow as a key,
      // not a focus move: emu-ui's game list, rows and console picker)
      all_keys = lv_obj_has_flag(focused, LV_OBJ_FLAG_USER_1);
      horizontal_widget = all_keys || lv_obj_check_type(focused, &lv_slider_class) ||
                          lv_obj_check_type(focused, &lv_dropdown_class) || lv_obj_check_type(focused, &lv_switch_class);
    }
  }
  uint32_t key = 0;
  if (st.a) key = LV_KEY_ENTER;
  else if (st.b) key = LV_KEY_ESC;
  else if (st.x) key = LV_KEY_HOME; // (the launcher's console picker)
  else if (st.up) key = all_keys ? LV_KEY_UP : LV_KEY_PREV;
  else if (st.down) key = all_keys ? LV_KEY_DOWN : LV_KEY_NEXT;
  else if (st.left) key = horizontal_widget ? LV_KEY_LEFT : LV_KEY_PREV;
  else if (st.right) key = horizontal_widget ? LV_KEY_RIGHT : LV_KEY_NEXT;
  if (key) {
    if (key != self->keypad_last_key_) {
      auto *group = lv_indev_get_group(indev);
      self->logger_.debug("keypad: key {} group {} focused {}", key, fmt::ptr(group),
                          fmt::ptr(group ? lv_group_get_focused(group) : nullptr));
    }
    self->keypad_last_key_ = key;
    data->key = key;
    data->state = LV_INDEV_STATE_PRESSED;
  } else {
    data->key = self->keypad_last_key_;
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

void Tab5Emu::on_touch(const TouchpadData &raw) {
  // convert from the raw (portrait, native) coordinates into the rotated
  // (landscape) coordinates used by LVGL and the games. The callback hands
  // over the primary finger; the BSP has every finger of the same update, and
  // the virtual gamepad wants all of them (d-pad and a face button at once).
  auto &bsp = Bsp::get();
  auto data = bsp.touchpad_convert(raw);
  const auto fingers = bsp.touch_state_convert(bsp.touch_state());
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  auto &t = touch_gamepad_;
  t.screen = data;
  t.num_points = 0;
  if (fingers.num_touch_points > 0) {
    for (size_t i = 0; i < fingers.num_touch_points && i < fingers.points.size() && t.num_points < t.kMaxPoints; i++) {
      t.points[t.num_points++] = {fingers.points[i].x, fingers.points[i].y};
    }
  } else if (data.num_touch_points > 0) {
    t.points[t.num_points++] = {data.x, data.y}; // a driver that only reports the primary point
  }
  update_touch_locked();
}

void Tab5Emu::update_touch_locked() {
  // Each finger holds the control it landed on; their presses are OR'd, so a
  // thumb on the d-pad and one on A both count. The link's test control's
  // finger is one more.
  auto &t = touch_gamepad_;
  t.last = t.screen;
  if (t.remote.fingers > 0) {
    t.last.num_touch_points = t.remote.fingers;
    t.last.x = t.remote.x;
    t.last.y = t.remote.y;
  }
  GamepadState state{};
  bool menu = false;
  if (touch_controls_.mode != TouchControls::Mode::POINTER) {
    // the controls (a virtual gamepad, or the game's own): each finger keeps
    // the control it landed on (touch_overlay.cpp)
    std::array<std::pair<int, int>, TouchGamepad::kMaxPoints + 1> points{};
    size_t n = 0;
    for (size_t i = 0; i < t.num_points && n < points.size(); i++) {
      points[n++] = t.points[i];
    }
    if (t.remote.fingers > 0 && n < points.size()) {
      points[n++] = {t.remote.x, t.remote.y};
    }
    track_fingers_locked(points.data(), n);
    state = controls_pad_;
  } else {
    // POINTER: no controls, but the menu's hot corner still works
    auto corner = [this](int x, int y) { return x >= static_cast<int>(lcd_width()) - 100 && y < 100; };
    for (size_t i = 0; i < t.num_points; i++) {
      menu |= corner(t.points[i].first, t.points[i].second);
    }
    if (t.remote.fingers > 0) {
      menu |= corner(t.remote.x, t.remote.y);
    }
  }
  if (menu) {
    menu_requested_ = true;
  }
  press_latch_.fetch_or(static_cast<uint16_t>(state.buttons & ~t.state.buttons), std::memory_order_relaxed);
  t.state = state;
}

void Tab5Emu::set_remote_touch(uint8_t fingers, uint16_t x, uint16_t y) {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  touch_gamepad_.remote = {fingers, std::min<int>(x, lcd_width() - 1), std::min<int>(y, lcd_height() - 1)};
  update_touch_locked();
}

Tab5Emu::TouchPoint Tab5Emu::touch_pointer(bool skip_gamepad) const {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  const auto &t = touch_gamepad_;
  auto off_pad = [&](int x, int y) {
    return !skip_gamepad || touch_controls_.mode == TouchControls::Mode::POINTER || hit_control_locked(x, y) == kNone;
  };
  if (t.remote.fingers > 0 && off_pad(t.remote.x, t.remote.y)) {
    return t.remote;
  }
  for (size_t i = 0; i < t.num_points; i++) {
    if (off_pad(t.points[i].first, t.points[i].second)) {
      return {static_cast<uint8_t>(t.num_points), t.points[i].first, t.points[i].second};
    }
  }
  return {};
}

std::pair<int, int> Tab5Emu::screen_to_frame(int x, int y, int width, int height) const {
  const int dw = std::max<int>(1, display_width_), dh = std::max<int>(1, display_height_);
  const int ox = (static_cast<int>(lcd_width()) - dw) / 2, oy = (static_cast<int>(lcd_height()) - dh) / 2;
  return {std::clamp((x - ox) * width / dw, 0, width - 1), std::clamp((y - oy) * height / dh, 0, height - 1)};
}

std::pair<int, int> Tab5Emu::frame_to_screen(int x, int y, int width, int height) const {
  const int dw = std::max<int>(1, display_width_), dh = std::max<int>(1, display_height_);
  const int ox = (static_cast<int>(lcd_width()) - dw) / 2, oy = (static_cast<int>(lcd_height()) - dh) / 2;
  width = std::max(1, width);
  height = std::max(1, height);
  return {ox + (2 * x + 1) * dw / (2 * width), oy + (2 * y + 1) * dh / (2 * height)};
}

void Tab5Emu::remote_pointer_read(lv_indev_t *indev, lv_indev_data_t *data) {
  // the link's test control's finger, for the LVGL menus (the touch screen
  // has its own input device, from the BSP)
  auto *self = static_cast<Tab5Emu *>(lv_indev_get_user_data(indev));
  std::lock_guard<std::mutex> lk(self->touch_gamepad_.mutex);
  const auto &r = self->touch_gamepad_.remote;
  if (r.fingers > 0) {
    // LVGL rotates what a pointer reads (the BSP's touch is the panel's
    // portrait coordinates): hand it the landscape point rotated back
    // (w x h: the rotated, landscape, resolution)
    auto *disp = lv_indev_get_display(indev);
    const int32_t w = lv_display_get_horizontal_resolution(disp);
    const int32_t h = lv_display_get_vertical_resolution(disp);
    switch (lv_display_get_rotation(disp)) {
    case LV_DISPLAY_ROTATION_90:
      data->point.x = r.y;
      data->point.y = w - 1 - r.x;
      break;
    case LV_DISPLAY_ROTATION_180:
      data->point.x = w - 1 - r.x;
      data->point.y = h - 1 - r.y;
      break;
    case LV_DISPLAY_ROTATION_270:
      data->point.x = h - 1 - r.y;
      data->point.y = r.x;
      break;
    default:
      data->point.x = r.x;
      data->point.y = r.y;
      break;
    }
    data->state = LV_INDEV_STATE_PRESSED;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

GamepadState Tab5Emu::gamepad_state() {
  GamepadState state;
  {
    std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
    state = touch_gamepad_.state;
  }
  // USB keyboard as a gamepad: arrows = d-pad, Z/X/A/S = A/B/X/Y (also
  // Ctrl/Alt), Enter = start, Shift / Backspace = select, Q/W = L/R, E/R =
  // L2/R2
  if (usb_keyboard_present()) {
    const auto kb = keyboard_state();
    auto key = [&](int usage) { return (kb.keys[usage >> 3] >> (usage & 7)) & 1; };
    state.up |= key(82);
    state.down |= key(81);
    state.left |= key(80);
    state.right |= key(79);
    state.a |= key(29) | key(0xE0);    // z, left ctrl
    state.b |= key(27) | key(0xE2);    // x, left alt
    state.x |= key(4);                 // a
    state.y |= key(22);                // s
    state.start |= key(40) | key(88);  // enter, keypad enter
    state.select |= key(0xE1) | key(42) | key(0xE5); // shift, backspace
    state.l |= key(20);                // q
    state.r |= key(26);                // w
    state.l2 |= key(8);                // e: a trigger counts as a shoulder too (the USB rule)
    state.r2 |= key(21);               // r
    state.l |= state.l2;
    state.r |= state.r2;
  }
  if (usb_gamepad_present()) {
    std::lock_guard<std::mutex> lk(hid_mutex_);
    state.buttons |= usb_gamepad_.buttons;
  }
  // buttons held by the USB link's test control (scripted input)
  state.buttons |= remote_buttons_.load(std::memory_order_relaxed);
  return state;
}

void Tab5Emu::set_remote_buttons(uint16_t buttons) {
  const uint16_t old = remote_buttons_.exchange(buttons, std::memory_order_relaxed);
  press_latch_.fetch_or(static_cast<uint16_t>(buttons & ~old), std::memory_order_relaxed);
}

GamepadState Tab5Emu::gamepad_state_latched() {
  GamepadState state = gamepad_state();
  state.buttons |= press_latch_.exchange(0, std::memory_order_relaxed);
  return state;
}

GamepadState Tab5Emu::touch_gamepad_state() const {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  return touch_gamepad_.state;
}

GamepadState Tab5Emu::usb_gamepad_state() const {
  std::lock_guard<std::mutex> lk(hid_mutex_);
  return usb_gamepad_;
}

GamepadAxes Tab5Emu::gamepad_axes() const {
  std::lock_guard<std::mutex> lk(hid_mutex_);
  return usb_gamepad_axes_;
}

GamepadDetail Tab5Emu::gamepad_detail() const {
  std::lock_guard<std::mutex> lk(hid_mutex_);
  return usb_gamepad_detail_;
}

void Tab5Emu::on_hid_gamepad_state(const GamepadState &state, bool menu, const GamepadAxes &axes,
                                   const GamepadDetail &detail) {
  {
    std::lock_guard<std::mutex> lk(hid_mutex_);
    press_latch_.fetch_or(static_cast<uint16_t>(state.buttons & ~usb_gamepad_.buttons),
                          std::memory_order_relaxed);
    usb_gamepad_ = state;
    usb_gamepad_axes_ = axes;
    usb_gamepad_detail_ = detail;
  }
  if (menu) {
    menu_requested_ = true;
  }
}

uint8_t *Tab5Emu::frame_buffer0() {
  if (!frame_buffers_[0]) {
    frame_buffers_[0] = static_cast<uint8_t *>(
        heap_caps_aligned_calloc(64, 1, FRAME_BUFFER_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  return frame_buffers_[0];
}

uint8_t *Tab5Emu::frame_buffer1() {
  if (!frame_buffers_[1]) {
    frame_buffers_[1] = static_cast<uint8_t *>(
        heap_caps_aligned_calloc(64, 1, FRAME_BUFFER_PIXELS * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  return frame_buffers_[1];
}

/////////////////////////////////////////////////////////////////////////////
// Video
/////////////////////////////////////////////////////////////////////////////

void *Tab5Emu::dpi_frame_buffer() {
  if (dpi_fb_) {
    return dpi_fb_;
  }
  // the panel's frame buffer (the one it scans out: the BSP keeps a single
  // buffer, CONFIG_M5STACK_TAB5_DPI_NUM_FBS = 1), so the PPA can scale and
  // rotate game frames straight into it
  const auto fbs = Bsp::get().frame_buffers();
  if (fbs.empty() || !fbs[0]) {
    logger_.error("No DPI panel frame buffer; was initialize_tab5() called?");
    return nullptr;
  }
  void *fb0 = fbs[0];
  dpi_fb_ = fb0;
  dpi_fb_bytes_ = Bsp::frame_buffer_size();
  logger_.info("DPI frame buffer at {} ({} bytes)", fb0, dpi_fb_bytes_);
  return dpi_fb_;
}

bool Tab5Emu::initialize_video() {
  if (video_task_) {
    return true;
  }
  if (!dpi_frame_buffer()) {
    return false;
  }
  ppa_client_config_t ppa_cfg = {};
  ppa_cfg.oper_type = PPA_OPERATION_SRM;
  ppa_cfg.max_pending_trans_num = 1;
  if (auto err = ppa_register_client(&ppa_cfg, &ppa_client_); err != ESP_OK) {
    logger_.error("Could not register a PPA client: {}", esp_err_to_name(err));
    return false;
  }
  // (a strip of the picture is scaled while the CPU converts the next one)
  blit_done_ = xSemaphoreCreateBinary();
  ppa_event_callbacks_t callbacks = {};
  callbacks.on_trans_done = [](ppa_client_handle_t, ppa_event_data_t *, void *done) {
    BaseType_t woken = pdFALSE;
    if (done) xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(done), &woken);
    return woken == pdTRUE;
  };
  if (auto err = ppa_client_register_event_callbacks(ppa_client_, &callbacks); err != ESP_OK || !blit_done_) {
    logger_.error("Could not register the PPA's callback: {}", esp_err_to_name(err));
    return false;
  }
  // the touch controls are laid over the picture by the PPA's other engine
  ppa_client_config_t blend_cfg = {};
  blend_cfg.oper_type = PPA_OPERATION_BLEND;
  blend_cfg.max_pending_trans_num = 1;
  if (auto err = ppa_register_client(&blend_cfg, &ppa_blend_client_); err != ESP_OK) {
    logger_.warn("no PPA blend client ({}): the CPU blends the touch controls in", esp_err_to_name(err));
    ppa_blend_client_ = nullptr;
  }
  // (the conversion tile is a game's: ensure_tile_buffer())
  cell_buf_ = static_cast<uint16_t *>(heap_caps_aligned_alloc(128, kOverlayCellBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!cell_buf_) {
    logger_.error("Could not allocate {} bytes for the overlay's cells", kOverlayCellBytes);
    return false;
  }
  overlay_grid_.resize(kOverlayGridCells); // (now: made in a game it would stay in the middle of the free PSRAM)
  // the big contiguous ROM arena (see rom_arena())
  reserve_rom_arena();
  logger_.info("PSRAM reservation: ROM arena at {} ({} KB)", fmt::ptr(rom_arena_), ROM_ARENA_BYTES / 1024);
  // and the audio resampler's output buffer: sized once here instead of
  // growing during the first game (where it lands in the arena's hole)
  audio_resample_buf_.reserve(64 * 1024);
  video_queue_ = xQueueCreate(1, sizeof(VideoFrame));
  frame_done_ = xSemaphoreCreateBinary();
  using namespace std::placeholders;
  video_task_ = espp::Task::make_unique({
      .callback = std::bind(&Tab5Emu::video_task_callback, this, _1, _2, _3),
      .task_config = {.name = "video",
                      .stack_size_bytes = 6 * 1024,
                      .priority = 20,
                      .core_id = 1,
                      .stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT},
  });
  video_task_->start();
  return true;
}

bool Tab5Emu::reserve_rom_arena() {
  if (rom_arena_) {
    return true;
  }
  rom_arena_ = static_cast<uint8_t *>(heap_caps_malloc(ROM_ARENA_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!rom_arena_) {
    logger_.warn("Could not reserve the {} byte ROM arena (psram free {}, largest {})", ROM_ARENA_BYTES,
                 heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return false;
  }
  logger_.debug("ROM arena at {}", fmt::ptr(rom_arena_));
  return true;
}

void Tab5Emu::release_rom_arena() {
  if (rom_arena_) {
    heap_caps_free(rom_arena_);
    rom_arena_ = nullptr;
  }
}

void Tab5Emu::display_size(size_t width, size_t height) {
  display_width_ = std::min(width, lcd_width());
  display_height_ = std::min(height, lcd_height());
  logger_.info("display size: {}x{}", display_width_, display_height_);
  clear_screen();
}

void Tab5Emu::native_size(size_t width, size_t height, int pitch) {
  native_width_ = width;
  native_height_ = height;
  native_pitch_ = pitch > 0 ? pitch : width;
  rotation_ = lv_display_get_rotation(lv_display_get_default());
  logger_.info("native size: {}x{} (pitch {})", native_width_, native_height_, native_pitch_);
}

void Tab5Emu::overlay_size(size_t width, size_t height, int pitch) {
  overlay_width_ = width;
  overlay_height_ = height;
  overlay_pitch_ = pitch > 0 ? static_cast<size_t>(pitch) : width;
  logger_.info("overlay size: {}x{} (pitch {})", overlay_width_, overlay_height_, overlay_pitch_);
}

IRAM_ATTR size_t Tab5Emu::staging_scale() const {
  // overlays are only supported on paletted frames
  if (!has_palette() || overlay_width_ == 0 || overlay_height_ == 0 || native_height_ == 0) {
    return 1;
  }
  return std::max<size_t>(1, (overlay_height_ + native_height_ - 1) / native_height_);
}

void Tab5Emu::palette(const uint16_t *palette, size_t size) {
  palette_ = palette;
  palette_size_ = size;
  if (palette && size) {
    // its frames will need them: now, as long as there is internal RAM in one
    // piece (Jedi Knight drew 49 frames a second with both in it, 41 with one)
    ensure_tile_buffer();
  }
}

void Tab5Emu::release_video_buffers() {
  wait_frames_done();
  // nothing is queued now, the video task is idle
  for (auto &tile : tile_buf_) {
    heap_caps_free(tile);
    tile = nullptr;
  }
  heap_caps_free(stage_buf_);
  stage_buf_ = nullptr;
  stage_pixels_ = 0;
  heap_caps_free(overlay_argb_);
  overlay_argb_ = nullptr;
  overlay_argb_tried_ = false;
  overlay_rects_.fill({});
  // the touch controls' masks too: made after the game had its memory, they
  // would stay in the middle of the free PSRAM (23 MB in one piece became 16)
  overlay_items_count_ = screen_items_count_ = 0;
  decltype(overlay_masks_)().swap(overlay_masks_);
  overlay_built_version_ = ~0u;
  for (auto &fb : frame_buffers_) {
    if (fb) {
      heap_caps_free(fb);
      fb = nullptr;
    }
  }
  native_width_ = native_height_ = native_pitch_ = 0;
  overlay_width_ = overlay_height_ = overlay_pitch_ = 0;
  palette_ = nullptr;
}

void Tab5Emu::clear_screen() {
  auto fb = dpi_frame_buffer();
  if (!fb) {
    return;
  }
  memset(fb, 0, dpi_fb_bytes_);
  esp_cache_msync(fb, dpi_fb_bytes_, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
  bars_dirty_ = true; // the touch controls in the side bars are gone
}

IRAM_ATTR void Tab5Emu::push_frame(const void *frame, const void *overlay, size_t overlay_row_begin,
                         size_t overlay_row_end) {
  if (!video_queue_) {
    return;
  }
  // overwrite: if the video task hasn't consumed the previous frame yet, the
  // game is running faster than the display and we drop the older one
  VideoFrame vf{frame, overlay, overlay_row_begin, overlay_row_end};
  std::lock_guard<std::mutex> lk(video_frame_mutex_);
  if (uxQueueMessagesWaiting(video_queue_) != 0) {
    frames_dropped_.fetch_add(1, std::memory_order_relaxed);
  }
  xQueueOverwrite(video_queue_, &vf);
}

bool Tab5Emu::frame_in_use(const void *frame) const {
  if (!video_queue_ || !frame) {
    return false;
  }
  std::lock_guard<std::mutex> lk(video_frame_mutex_);
  if (converting_frame_.load(std::memory_order_acquire) == frame) {
    return true;
  }
  VideoFrame vf{nullptr, nullptr, 0, 0};
  return xQueuePeek(video_queue_, &vf, 0) == pdTRUE && vf.frame == frame;
}

IRAM_ATTR bool Tab5Emu::frame_slot_free() const {
  return video_queue_ == nullptr || uxQueueMessagesWaiting(video_queue_) == 0;
}

Tab5Emu::VideoStats Tab5Emu::video_stats(bool reset) {
  auto stats = video_stats_;
  if (reset) {
    video_stats_ = {};
  }
  return stats;
}

IRAM_ATTR void Tab5Emu::wait_frame(uint32_t timeout_ms) {
  if (frame_done_) {
    // (pdMS_TO_TICKS multiplies in TickType_t: past ~71 minutes it would
    // wrap, so those wait forever)
    const TickType_t ticks =
        timeout_ms >= portMAX_DELAY / configTICK_RATE_HZ ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    xSemaphoreTake(frame_done_, std::max<TickType_t>(1, ticks));
  }
}

bool Tab5Emu::wait_frames_done(uint32_t timeout_ms) {
  const auto done = [this] {
    std::lock_guard<std::mutex> lk(video_frame_mutex_);
    return frame_slot_free() && converting_frame_.load(std::memory_order_acquire) == nullptr;
  };
  const int64_t end = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000;
  while (!done()) {
    const int64_t left = end - esp_timer_get_time();
    if (left <= 0) {
      return false;
    }
    // (it may return for an earlier frame, and another waiter may take the
    // one for this: so a short time, and once more)
    wait_frame(static_cast<uint32_t>(std::min<int64_t>(left / 1000 + 1, 20)));
  }
  return true;
}

bool Tab5Emu::ensure_tile_buffer() {
  // Called when a game has a palette, or for its first frame that needs them
  // otherwise. The tiles take what internal RAM they can get and leave some:
  // there the conversion's writes and the PPA's reads don't go to
  // PSRAM. 128-byte aligned, so the PPA's cache sync covers exactly the buffer.
  std::lock_guard<std::mutex> lk(tile_mutex_); // (the game's task, and the video task)
  // (little is enough: a USB device plugged in during the game has its buffers
  // and tasks' stacks in PSRAM)
  constexpr size_t leave = 6 * 1024;
  for (auto &tile : tile_buf_) {
    if (!tile && heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) >= TILE_BYTES + leave) {
      tile = static_cast<uint16_t *>(
          heap_caps_aligned_alloc(128, TILE_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
    }
    if (!tile) {
      logger_.warn("No internal RAM for a {} byte video tile ({} free, largest {}); using PSRAM", TILE_BYTES,
                   heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                   heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
      tile = static_cast<uint16_t *>(heap_caps_aligned_alloc(128, TILE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!tile) {
      logger_.error("Could not allocate {} bytes for a video tile", TILE_BYTES);
      return false;
    }
  }
  return true;
}

bool Tab5Emu::ensure_stage_buffer(size_t pixels) {
  if (stage_pixels_ < pixels) {
    heap_caps_free(stage_buf_);
    stage_buf_ = static_cast<uint16_t *>(
        heap_caps_aligned_alloc(128, (pixels * sizeof(uint16_t) + 127) & ~size_t(127), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    stage_pixels_ = stage_buf_ ? pixels : 0;
  }
  return stage_buf_ != nullptr;
}

IRAM_ATTR Tab5Emu::Layout Tab5Emu::layout() const {
  Layout lo{};
  // the LVGL rotation the GUI configured; the BSP's flush uses the identical
  // LVGL->PPA mapping, so the game frames come out the same way up as the GUI
  // (read when the game set its frame size: not LVGL code every frame)
  const auto rotation = static_cast<lv_display_rotation_t>(rotation_);
  lo.angle = PPA_SRM_ROTATION_ANGLE_0;
  lo.swap = false;
  switch (rotation) {
  case LV_DISPLAY_ROTATION_90:
    lo.angle = PPA_SRM_ROTATION_ANGLE_90;
    lo.swap = true;
    break;
  case LV_DISPLAY_ROTATION_180:
    lo.angle = PPA_SRM_ROTATION_ANGLE_180;
    break;
  case LV_DISPLAY_ROTATION_270:
    lo.angle = PPA_SRM_ROTATION_ANGLE_270;
    lo.swap = true;
    break;
  default:
    break;
  }
  // panel (native) picture size
  const uint32_t pic_w = Bsp::display_width();  // 720
  const uint32_t pic_h = Bsp::display_height(); // 1280
  const uint32_t in_w = staging_width();
  const uint32_t in_h = staging_height();
  // the PPA scales in 1/16 steps; use the ratio it will actually apply so the
  // tiles line up exactly
  auto quantize = [](float s) { return std::floor(s * 16.0f) / 16.0f; };
  lo.scale_x = quantize(static_cast<float>(display_width_) / static_cast<float>(in_w));
  lo.scale_y = quantize(static_cast<float>(display_height_) / static_cast<float>(in_h));
  lo.out_w = static_cast<uint32_t>(in_w * lo.scale_x);
  lo.out_h = static_cast<uint32_t>(in_h * lo.scale_y);
  // centered; a centered box has the same offsets whichever way it is rotated
  lo.off_x = lo.swap ? (pic_w - lo.out_h) / 2 : (pic_w - lo.out_w) / 2;
  lo.off_y = lo.swap ? (pic_h - lo.out_w) / 2 : (pic_h - lo.out_h) / 2;
  // the picture's landscape box, from where on the panel it is (with an odd
  // margin the two sides differ by a pixel, and which is which depends on the
  // rotation)
  const int W = static_cast<int>(lcd_width()), H = static_cast<int>(lcd_height());
  const int ow = static_cast<int>(lo.out_w), oh = static_cast<int>(lo.out_h);
  const int ox = static_cast<int>(lo.off_x), oy = static_cast<int>(lo.off_y);
  switch (lo.angle) {
  case PPA_SRM_ROTATION_ANGLE_90: // panel (y, W - 1 - x)
    lo.box_x0 = W - oy - ow;
    lo.box_y0 = ox;
    break;
  case PPA_SRM_ROTATION_ANGLE_270: // panel (H - 1 - y, x)
    lo.box_x0 = oy;
    lo.box_y0 = H - ox - oh;
    break;
  case PPA_SRM_ROTATION_ANGLE_180:
    lo.box_x0 = W - ox - ow;
    lo.box_y0 = H - oy - oh;
    break;
  default:
    lo.box_x0 = ox;
    lo.box_y0 = oy;
    break;
  }
  return lo;
}

Tab5Emu::PanelRect Tab5Emu::panel_rect(const Layout &lo, size_t x, size_t y, size_t w, size_t h) const {
  // the rect's scaled place in landscape (logical) space; tile origins are
  // multiples of 16 so these are exact for any 1/16-step scale
  const uint32_t X0 = static_cast<uint32_t>(std::lround(x * lo.scale_x));
  const uint32_t Y0 = static_cast<uint32_t>(std::lround(y * lo.scale_y));
  const uint32_t X1 = static_cast<uint32_t>(std::lround((x + w) * lo.scale_x));
  const uint32_t Y1 = static_cast<uint32_t>(std::lround((y + h) * lo.scale_y));
  // where that rect lands on the panel (same mapping as lv_display_rotate_area)
  uint32_t bx = 0, by = 0, cols = X1 - X0, rows = Y1 - Y0;
  switch (lo.angle) {
  case PPA_SRM_ROTATION_ANGLE_90:
    bx = Y0;
    by = lo.out_w - X1;
    std::swap(cols, rows);
    break;
  case PPA_SRM_ROTATION_ANGLE_180:
    bx = lo.out_w - X1;
    by = lo.out_h - Y1;
    break;
  case PPA_SRM_ROTATION_ANGLE_270:
    bx = lo.out_h - Y1;
    by = X0;
    std::swap(cols, rows);
    break;
  default:
    bx = X0;
    by = Y0;
    break;
  }
  const int box_x0 = lo.box_x0, box_y0 = lo.box_y0;
  return {lo.off_x + bx,
          lo.off_y + by,
          cols,
          rows,
          box_x0 + static_cast<int>(X0),
          box_y0 + static_cast<int>(Y0),
          box_x0 + static_cast<int>(X1),
          box_y0 + static_cast<int>(Y1)};
}

// The PPA's fill engine for fill16(), checked once against the CPU: a block
// at an unaligned start inside a strided picture must come back with exactly
// the raw value inside and the pixels around it untouched, or fill16() stays
// off and the cores fill on the CPU.
//
// A client per core: the driver's clients are not to be shared between tasks
// (MGS's two raster workers filling through one client left a transaction
// that never completed, and both workers waiting on it), and each one's
// mutex keeps it to one task at a time on its core.
bool Tab5Emu::init_ppa_fill() {
  ppa_client_config_t cfg = {};
  cfg.oper_type = PPA_OPERATION_FILL;
  cfg.max_pending_trans_num = 1;
  for (int i = 0; i < 2; i++) {
    ppa_fill_mutex_[i] = xSemaphoreCreateMutex();
    if (auto err = ppa_register_client(&cfg, &ppa_fill_client_[i]); err != ESP_OK || !ppa_fill_mutex_[i]) {
      logger_.warn("no PPA fill client ({}): fills stay on the CPU", esp_err_to_name(err));
      for (int j = 0; j <= i; j++) {
        if (ppa_fill_client_[j]) {
          ppa_unregister_client(ppa_fill_client_[j]);
          ppa_fill_client_[j] = nullptr;
        }
      }
      return false;
    }
  }
  size_t align = 0;
  if (esp_cache_get_alignment(MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA, &align) == ESP_OK && align > 0) {
    ppa_fill_align_ = align;
  }
  constexpr size_t W = 128, H = 6, BX = 5, BY = 2, BW = 77, BH = 3;
  constexpr uint16_t BG = 0x1234, C = 0xA5C3;
  auto *buf = static_cast<uint16_t *>(heap_caps_aligned_alloc(ppa_fill_align_, W * H * 2, MALLOC_CAP_SPIRAM));
  bool ok = buf != nullptr;
  if (ok) {
    for (size_t i = 0; i < W * H; i++) {
      buf[i] = BG;
    }
    esp_cache_msync(buf, W * H * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    ok = fill16_on(0, buf, W, H, BX, BY, BW, BH, C) && fill16_on(1, buf, W, H, BX, BY, BW, BH, C);
    for (size_t y = 0; ok && y < H; y++) {
      for (size_t x = 0; x < W; x++) {
        const bool in = y >= BY && y < BY + BH && x >= BX && x < BX + BW;
        if (buf[y * W + x] != (in ? C : BG)) {
          logger_.warn("PPA fill self-test: pixel {},{} is {:#06x}, expected {:#06x}", x, y, buf[y * W + x],
                       in ? C : BG);
          ok = false;
          break;
        }
      }
    }
    heap_caps_free(buf);
  }
  if (!ok) {
    for (auto &cl : ppa_fill_client_) {
      ppa_unregister_client(cl);
      cl = nullptr;
    }
    logger_.warn("PPA fill self-test failed: fills stay on the CPU");
    return false;
  }
  logger_.info("PPA fill ready (PSRAM alignment {} B)", ppa_fill_align_);
  return true;
}

bool Tab5Emu::fill16_ready() {
  std::call_once(ppa_fill_once_, [this] { init_ppa_fill(); });
  return ppa_fill_client_[1] != nullptr;
}

bool Tab5Emu::fill16(void *base, size_t stride, size_t rows, size_t x, size_t y, size_t w, size_t h, uint16_t c) {
  return fill16_on(esp_cpu_get_core_id() & 1, base, stride, rows, x, y, w, h, c);
}

bool Tab5Emu::fill16_on(int idx, void *base, size_t stride, size_t rows, size_t x, size_t y, size_t w, size_t h,
                        uint16_t c) {
  const auto b = reinterpret_cast<uintptr_t>(base);
  const size_t align = ppa_fill_align_;
  if (!ppa_fill_client_[idx] || !w || !h || x + w > stride || y + h > rows || !esp_ptr_external_ram(base) ||
      (b & (align - 1)) || ((stride * 2) & (align - 1))) {
    static bool told;
    if (ppa_fill_client_[idx] && !told) {
      told = true;
      logger_.warn("fill16 declined: base {} (alignment {}), stride {}, rows {}, block {},{} {}x{}", base, align,
                   stride, rows, x, y, w, h);
    }
    return false;
  }
  ppa_fill_oper_config_t f = {};
  f.out.buffer = base;
  f.out.buffer_size = stride * 2 * rows;
  f.out.pic_w = stride;
  f.out.pic_h = rows;
  f.out.block_offset_x = x;
  f.out.block_offset_y = y;
  f.out.fill_cm = PPA_FILL_COLOR_MODE_RGB565;
  f.fill_block_w = w;
  f.fill_block_h = h;
  // the fill takes ARGB8888 and keeps each channel's top bits for RGB565, so
  // a raw 16-bit value goes in as its three fields shifted up: exact for any
  // value (the PSX's BGR555 + mask bit included)
  f.fill_argb_color.r = (c >> 11) << 3;
  f.fill_argb_color.g = ((c >> 5) & 0x3F) << 2;
  f.fill_argb_color.b = (c & 0x1F) << 3;
  f.fill_argb_color.a = 0xFF;
  f.mode = PPA_TRANS_MODE_BLOCKING;
  // the driver writes back and invalidates the block's rows before the
  // transfer; dropping them again after it leaves nothing the cache fetched
  // meanwhile (a prefetch, another core reading beside the block)
  xSemaphoreTake(ppa_fill_mutex_[idx], portMAX_DELAY);
  const esp_err_t err = ppa_do_fill(ppa_fill_client_[idx], &f);
  xSemaphoreGive(ppa_fill_mutex_[idx]);
  if (err != ESP_OK) {
    return false;
  }
  esp_cache_msync(reinterpret_cast<uint8_t *>(base) + y * stride * 2, h * stride * 2, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
  return true;
}

IRAM_ATTR bool Tab5Emu::blit_rect(const Layout &lo, size_t x0, size_t y0, size_t tw, size_t th, size_t c0, size_t cw,
                                  size_t r0, size_t rh, void *out, size_t out_bytes, uint32_t out_w, uint32_t out_h,
                                  uint32_t col_base, uint32_t row_base, bool wait) {
  if (!ppa_client_) {
    return false;
  }
  const auto r = panel_rect(lo, x0 + c0, y0 + r0, cw, rh);
  ppa_srm_oper_config_t srm = {};
  srm.in.buffer = blit_src_;
  srm.in.pic_w = blit_src_pitch_;
  srm.in.pic_h = blit_src_rows_;
  srm.in.block_w = cw;
  srm.in.block_h = rh;
  srm.in.block_offset_x = c0;
  srm.in.block_offset_y = r0;
  srm.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  srm.out.buffer = out;
  srm.out.buffer_size = out_bytes;
  srm.out.pic_w = out_w;
  srm.out.pic_h = out_h;
  srm.out.block_offset_x = r.col - col_base;
  srm.out.block_offset_y = r.row - row_base;
  srm.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  srm.rotation_angle = lo.angle;
  srm.scale_x = lo.scale_x;
  srm.scale_y = lo.scale_y;
  srm.mode = wait ? PPA_TRANS_MODE_BLOCKING : PPA_TRANS_MODE_NON_BLOCKING;
  if (!wait) {
    // Never while another is under way: the driver may leave one that comes in
    // just as the last one ends in its queue. blit_done_ is given after that.
    srm.user_data = blit_done_;
    xSemaphoreTake(blit_done_, 0);
  }
  auto err = ppa_do_scale_rotate_mirror(ppa_client_, &srm);
  if (err != ESP_OK) {
    logger_.error_rate_limited("PPA scale/rotate failed: {} (tile {},{} {}x{} block {},{} {}x{} -> {},{})",
                               esp_err_to_name(err), x0, y0, tw, th, c0, r0, cw, rh, r.col - col_base,
                               r.row - row_base);
    return false;
  }
  return true;
}

IRAM_ATTR bool Tab5Emu::blit_tile(const Layout &lo, size_t x0, size_t y0, size_t tw, size_t th) {
  auto fb = dpi_frame_buffer();
  if (!fb) {
    return false;
  }
  return blit_rect(lo, x0, y0, tw, th, 0, tw, 0, th, fb, dpi_fb_bytes_, Bsp::display_width(), Bsp::display_height(),
                   0, 0, false);
}

bool Tab5Emu::blit_tile_overlay(const Layout &lo, size_t x0, size_t y0, size_t tw, size_t th) {
  auto *fb = static_cast<uint16_t *>(dpi_frame_buffer());
  if (!fb || !ppa_client_) {
    return false;
  }
  // The tile in cells of 16 x 16 staging pixels (exact scaled positions),
  // merged into rectangles of cells under a control, and of others. The
  // others go straight to the panel. One under controls is scaled into the
  // cell buffer, and from there to the panel with the controls laid over it.
  // Each panel pixel is written once. (The CPU blended the controls in, a
  // column of 16 at a time: 20 ms of Quake's frames.)
  constexpr size_t B = 16;
  enum : uint8_t { kFree, kCovered, kDone };
  const size_t nc = (tw + B - 1) / B, nr = (th + B - 1) / B;
  if (nc * nr > overlay_grid_.size()) {
    return false;
  }
  auto at = [&](size_t c, size_t r) -> uint8_t & { return overlay_grid_[c * nr + r]; };
  for (size_t c = 0; c < nc; c++) {
    for (size_t r = 0; r < nr; r++) {
      at(c, r) = kFree;
      if ((c + 1) * B <= tw && (r + 1) * B <= th) {
        const auto p = panel_rect(lo, x0 + c * B, y0 + r * B, B, B);
        if (overlay_covers(p.x0, p.y0, p.x1, p.y1)) at(c, r) = kCovered;
      }
    }
  }
  const uint32_t pw = Bsp::display_width(), ph = Bsp::display_height();
  bool ok = true;
  // staging pixels [c0, c0 + cw) x [r0, r0 + rh) of the tile, with the overlay
  auto with_overlay = [&](size_t c0, size_t cw, size_t r0, size_t rh) {
    const auto pr = panel_rect(lo, x0 + c0, y0 + r0, cw, rh);
    const size_t cell_bytes = (static_cast<size_t>(pr.cols) * pr.rows * sizeof(uint16_t) + 127) & ~size_t(127);
    auto *cell = cell_buf_;
    ok &= blit_rect(lo, x0, y0, tw, th, c0, cw, r0, rh, cell, cell_bytes, pr.cols, pr.rows, pr.col, pr.row);
    if (const uint32_t *argb = overlay_argb(lo, pr)) {
      ppa_blend_oper_config_t blend = {};
      blend.in_bg.buffer = cell;
      blend.in_bg.pic_w = blend.in_bg.block_w = pr.cols;
      blend.in_bg.pic_h = blend.in_bg.block_h = pr.rows;
      blend.in_bg.blend_cm = PPA_BLEND_COLOR_MODE_RGB565;
      blend.in_fg = blend.in_bg;
      blend.in_fg.buffer = argb;
      blend.in_fg.blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888;
      blend.out.buffer = fb;
      blend.out.buffer_size = dpi_fb_bytes_;
      blend.out.pic_w = pw;
      blend.out.pic_h = ph;
      blend.out.block_offset_x = pr.col;
      blend.out.block_offset_y = pr.row;
      blend.out.blend_cm = PPA_BLEND_COLOR_MODE_RGB565;
      // (one after the other: with the blend left to run beside the next
      // scaling both waited for the memory, for 2 ms of Quake's 30, and now
      // and then for ever)
      blend.mode = PPA_TRANS_MODE_BLOCKING;
      if (auto err = ppa_do_blend(ppa_blend_client_, &blend); err != ESP_OK) {
        logger_.error_rate_limited("PPA blend failed: {}", esp_err_to_name(err));
        ok = false;
      }
      return;
    }
    esp_cache_msync(cell, cell_bytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C); // the PPA wrote it
    blend_overlay_cell(lo, cell, pr);
    ppa_srm_oper_config_t copy = {};
    copy.in.buffer = cell;
    copy.in.pic_w = pr.cols;
    copy.in.pic_h = pr.rows;
    copy.in.block_w = pr.cols;
    copy.in.block_h = pr.rows;
    copy.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    copy.out.buffer = fb;
    copy.out.buffer_size = dpi_fb_bytes_;
    copy.out.pic_w = pw;
    copy.out.pic_h = ph;
    copy.out.block_offset_x = pr.col;
    copy.out.block_offset_y = pr.row;
    copy.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
    copy.scale_x = 1.0f;
    copy.scale_y = 1.0f;
    copy.mode = PPA_TRANS_MODE_BLOCKING;
    if (auto err = ppa_do_scale_rotate_mirror(ppa_client_, &copy); err != ESP_OK) {
      logger_.error_rate_limited("PPA overlay copy failed: {}", esp_err_to_name(err));
      ok = false;
    }
  };
  for (size_t c = 0; c < nc; c++) {
    for (size_t r = 0; r < nr; r++) {
      const uint8_t kind = at(c, r);
      if (kind == kDone) continue;
      // as many rows of this kind as there are, then as many columns with all of them
      size_t r1 = r + 1, c1 = c + 1;
      while (r1 < nr && at(c, r1) == kind) r1++;
      auto same = [&](size_t cc) {
        for (size_t k = r; k < r1; k++) {
          if (at(cc, k) != kind) return false;
        }
        return true;
      };
      while (c1 < nc && same(c1)) c1++;
      for (size_t cc = c; cc < c1; cc++) {
        for (size_t k = r; k < r1; k++) at(cc, k) = kDone;
      }
      const size_t c0 = c * B, cw = std::min(c1 * B, tw) - c0, r0 = r * B, rh = std::min(r1 * B, th) - r0;
      if (kind == kFree) {
        ok &= blit_rect(lo, x0, y0, tw, th, c0, cw, r0, rh, fb, dpi_fb_bytes_, pw, ph, 0, 0);
        continue;
      }
      // (as much of it at a time as the cell buffer holds)
      const auto one = panel_rect(lo, x0 + c0, y0 + r0, cw, B);
      const size_t row_bytes = (static_cast<size_t>(one.cols) + 1) * (one.rows + 1) * sizeof(uint16_t);
      const size_t most = std::max<size_t>(1, (kOverlayCellBytes - 128) / row_bytes) * B;
      if (row_bytes + 128 > kOverlayCellBytes) {
        ok = false; // (not with the controls there are: a cell row across the whole picture)
        continue;
      }
      for (size_t k = 0; k < rh; k += most) {
        with_overlay(c0, cw, r0 + k, std::min(most, rh - k));
      }
    }
  }
  return ok;
}

IRAM_ATTR bool Tab5Emu::video_task_callback(std::mutex &m, std::condition_variable &cv, bool &task_notified) {
  VideoFrame vf{nullptr, nullptr, 0, 0};
  // wait for a frame, then take it and mark it converting in one step, so
  // frame_in_use() never sees it in neither place
  if (xQueuePeek(video_queue_, &vf, portMAX_DELAY) != pdTRUE) {
    return false;
  }
  {
    std::lock_guard<std::mutex> lk(video_frame_mutex_);
    if (xQueueReceive(video_queue_, &vf, 0) != pdTRUE) {
      return false;
    }
    converting_frame_.store(vf.frame, std::memory_order_release);
  }
  // (cleared before frame_done_ is given, so a wait_frame() woken by it sees
  // the frame free)
  if (vf.frame == nullptr) {
    clear_screen();
    converting_frame_.store(nullptr, std::memory_order_release);
    xSemaphoreGive(frame_done_);
    return false;
  }
  if (native_width_ == 0 || native_height_ == 0) {
    converting_frame_.store(nullptr, std::memory_order_release);
    xSemaphoreGive(frame_done_);
    return false;
  }
  const auto t0 = esp_timer_get_time();
  const uint32_t c0 = esp_cpu_get_cycle_count();
  const auto lo = layout();
  // A picture of another size or place than the last one's: what that one
  // drew around it goes. (Here, not where the size is set: a frame of the
  // old size may still be on its way to the panel then. The scaler's 1/16
  // steps leave a few rows free at the top and bottom, and which ones depends
  // on the size: ScummVM's orange start screen stayed there as two lines.)
  if (const PictureBox box{lo.off_x, lo.off_y, lo.out_w, lo.out_h}; box != drawn_box_) {
    clear_screen();
    drawn_box_ = box;
  }
  const size_t sw = staging_width();
  const size_t sh = staging_height();
  overlay_rects_used_ = overlay_argb_used_ = 0;
  // the touch controls' overlay: the panel scans this buffer out, so drawn
  // over the game afterwards the controls would flicker; each pixel is
  // written once, the game's with the overlay's (touch_overlay.cpp)
  begin_overlay_frame(lo);
  const bool overlay_full_res = !overlay_staging_ && screen_items_count_ > 0;
  // Tile along the axis that maps to panel rows: the PPA driver cache-syncs
  // every panel row a block touches, so a tile should cover few panel rows.
  // Tile origins are multiples of 16 pixels so they scale to exact positions.
  size_t tw = sw, th = sh;
  // An RGB565 frame in PSRAM goes to the PPA as it is, in one piece: copied
  // through the tile it went through the L2 cache, a column of it at a time,
  // and took the game's data out of there (up to 600 KB a frame).
  const bool straight = !has_palette() && !vf.overlay && overlay_items_count_ == 0 && staging_scale() == 1 &&
                        esp_ptr_external_ram(vf.frame);
  // Others are converted, in tiles in internal RAM: the PPA scales one while
  // the CPU converts the next into the other buffer. With touch controls over
  // the picture all at once, into PSRAM: each tile would cut them up again.
  const bool controls = overlay_full_res && overlay_covers(lo.box_x0, lo.box_y0, lo.box_x0 + static_cast<int>(lo.out_w),
                                                           lo.box_y0 + static_cast<int>(lo.out_h));
  constexpr size_t tile_pixels = TILE_BYTES / sizeof(uint16_t);
  uint16_t *converted[2] = {nullptr, nullptr};
  if (!straight) {
    if ((controls || 16 * (lo.swap ? sh : sw) > tile_pixels) && ensure_stage_buffer(sw * sh)) {
      converted[0] = converted[1] = stage_buf_;
    } else if (16 * (lo.swap ? sh : sw) <= tile_pixels && ensure_tile_buffer()) {
      converted[0] = tile_buf_[0];
      converted[1] = tile_buf_[1];
      if (sw * sh > tile_pixels) {
        if (lo.swap) {
          tw = (tile_pixels / sh) & ~size_t(15);
        } else {
          th = (tile_pixels / sw) & ~size_t(15);
        }
      }
    } else {
      converting_frame_.store(nullptr, std::memory_order_release);
      xSemaphoreGive(frame_done_);
      return false;
    }
  }
  bool under_way = false; // a blit
  auto wait_blit = [&]() {
    if (under_way && xSemaphoreTake(blit_done_, pdMS_TO_TICKS(200)) != pdTRUE) {
      logger_.error_rate_limited("the PPA did not finish a tile");
    }
    under_way = false;
  };
  uint64_t convert_us = 0, blit_us = 0;
  uint32_t tiles = 0;
  for (size_t y0 = 0; y0 < sh; y0 += th) {
    const size_t h = std::min(th, sh - y0);
    for (size_t x0 = 0; x0 < sw; x0 += tw) {
      const size_t w = std::min(tw, sw - x0);
      const auto t1 = esp_timer_get_time();
      if (straight) {
        blit_src_ = vf.frame;
        blit_src_pitch_ = native_pitch_;
        blit_src_rows_ = h;
      } else {
        uint16_t *tile = converted[tiles % 2];
        convert_tile(vf.frame, vf.overlay, vf.overlay_row_begin, vf.overlay_row_end, x0, y0, w, h, tile);
        if (overlay_items_count_) {
          blend_overlay_tile(tile, static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(w),
                             static_cast<int>(h));
        }
        blit_src_ = tile;
        blit_src_pitch_ = w;
        blit_src_rows_ = h;
      }
      const auto t2 = esp_timer_get_time();
      wait_blit(); // (the one before: the other buffer is free then)
      if (controls) {
        blit_tile_overlay(lo, x0, y0, w, h);
      } else {
        under_way = blit_tile(lo, x0, y0, w, h);
      }
      const auto t3 = esp_timer_get_time();
      convert_us += t2 - t1;
      blit_us += t3 - t2;
      tiles++;
    }
  }
  const auto t4 = esp_timer_get_time();
  wait_blit();
  blit_us += esp_timer_get_time() - t4;
  video_stats_.convert_us += convert_us;
  video_stats_.blit_us += blit_us;
  video_stats_.frames++;
  video_stats_.tiles += tiles;
  update_frame_time(esp_timer_get_time() - t0);
  blit_cycles_.fetch_add(esp_cpu_get_cycle_count() - c0, std::memory_order_relaxed);
  frames_blitted_.fetch_add(1, std::memory_order_relaxed);
  converting_frame_.store(nullptr, std::memory_order_release);
  xSemaphoreGive(frame_done_);
  return false;
}

// Convert the staging rect [x0,x0+tw)x[y0,y0+th) into `tile` (pitch
// tw). The staging frame is the native frame upscaled by staging_scale()
// (nearest neighbour) with the overlay drawn 1:1 on top, centered, palette
// index 0 transparent.
IRAM_ATTR void Tab5Emu::convert_tile(const void *frame, const void *overlay, size_t ov_r0, size_t ov_r1, size_t x0, size_t y0,
                           size_t tw, size_t th, uint16_t *tile) {
  const size_t k = staging_scale();
  const size_t sw = staging_width();
  const size_t sh = staging_height();
  if (!has_palette()) {
    // RGB565 native frames: no overlay support (k == 1), plain copy
    const uint16_t *src = static_cast<const uint16_t *>(frame);
    for (size_t r = 0; r < th; r++) {
      memcpy(tile + r * tw, src + (y0 + r) * native_pitch_ + x0, tw * sizeof(uint16_t));
    }
    return;
  }
  const uint8_t *src = static_cast<const uint8_t *>(frame);
  const uint16_t *pal = palette_;
  // Each index is masked to the palette's size (a power of two), as on the
  // box: a core may keep flags in the upper bits. smsplus marks sprite and
  // priority pixels with 0x40 / 0x20 in its 32-color palette, so unmasked its
  // sprites took their colors from whatever followed the palette in memory.
  const uint8_t m = static_cast<uint8_t>(palette_size_ - 1 < 256 ? palette_size_ - 1 : 0xFF);
  typedef uint32_t __attribute__((may_alias)) Word;
  for (size_t r = 0; r < th; r++) {
    const size_t Y = y0 + r;
    uint16_t *dst = tile + r * tw;
    if (k > 1 && (Y % k) != 0 && r > 0) {
      // same native row as the previous staging row
      memcpy(dst, dst - tw, tw * sizeof(uint16_t));
      continue;
    }
    const uint8_t *row = src + (Y / k) * native_pitch_;
    if (k == 1) {
      const uint8_t *s = row + x0;
      size_t x = 0;
      if (((reinterpret_cast<uintptr_t>(s) | reinterpret_cast<uintptr_t>(dst)) & 3) == 0) {
        // four at a time: one load of the frame, two stores
        const uint32_t m4 = m * 0x01010101u;
        const auto *s32 = reinterpret_cast<const Word *>(s);
        auto *d32 = reinterpret_cast<Word *>(dst);
        for (; x + 4 <= tw; x += 4, d32 += 2) {
          const uint32_t four = *s32++ & m4;
          d32[0] = pal[four & 0xFF] | static_cast<uint32_t>(pal[(four >> 8) & 0xFF]) << 16;
          d32[1] = pal[(four >> 16) & 0xFF] | static_cast<uint32_t>(pal[four >> 24]) << 16;
        }
      }
      for (; x + 4 <= tw; x += 4) {
        dst[x + 0] = pal[s[x + 0] & m];
        dst[x + 1] = pal[s[x + 1] & m];
        dst[x + 2] = pal[s[x + 2] & m];
        dst[x + 3] = pal[s[x + 3] & m];
      }
      for (; x < tw; x++) {
        dst[x] = pal[s[x] & m];
      }
    } else if (k == 2 && (x0 % 2) == 0 && (tw % 2) == 0) {
      // write pixel pairs as 32-bit words
      const uint8_t *s = row + x0 / 2;
      uint32_t *d32 = reinterpret_cast<uint32_t *>(dst);
      const size_t n = tw / 2;
      for (size_t i = 0; i < n; i++) {
        const uint32_t p = pal[s[i] & m];
        d32[i] = p | (p << 16);
      }
    } else {
      for (size_t x = 0; x < tw; x++) {
        dst[x] = pal[row[(x0 + x) / k] & m];
      }
    }
  }
  if (!overlay || overlay_width_ == 0 || overlay_height_ == 0) {
    return;
  }
  // keyed overlay, 1:1, centered in the staging frame; only the overlay rows
  // in [ov_r0, ov_r1) can hold visible pixels. 4-pixel groups that are all
  // transparent are skipped cheaply.
  const size_t ow = std::min(overlay_width_, sw);
  const size_t oh = std::min(overlay_height_, sh);
  const size_t ox = (sw - ow) / 2;
  const size_t oy = (sh - oh) / 2;
  // overlay row / column ranges (in overlay pixels) intersecting this tile
  const size_t sy0 = std::max(oy, y0), sy1 = std::min(oy + oh, y0 + th);
  const size_t sx0 = std::max(ox, x0), sx1 = std::min(ox + ow, x0 + tw);
  if (sy1 <= sy0 || sx1 <= sx0) {
    return;
  }
  const size_t r0 = std::max(ov_r0, sy0 - oy);
  const size_t r1 = std::min(ov_r1, sy1 - oy);
  const size_t c0 = sx0 - ox;
  const size_t c1 = sx1 - ox;
  if (r1 <= r0) {
    return;
  }
  const uint8_t *ov = static_cast<const uint8_t *>(overlay);
  for (size_t r = r0; r < r1; r++) {
    const uint8_t *row = ov + r * overlay_pitch_;
    uint16_t *dst = tile + (oy + r - y0) * tw + (ox - x0);
    size_t c = c0;
    for (; c + 4 <= c1; c += 4) {
      uint32_t word;
      memcpy(&word, row + c, sizeof(word));
      if (word == 0) {
        continue;
      }
      if (row[c + 0]) dst[c + 0] = pal[row[c + 0] & m];
      if (row[c + 1]) dst[c + 1] = pal[row[c + 1] & m];
      if (row[c + 2]) dst[c + 2] = pal[row[c + 2] & m];
      if (row[c + 3]) dst[c + 3] = pal[row[c + 3] & m];
    }
    for (; c < c1; c++) {
      if (row[c]) dst[c] = pal[row[c] & m];
    }
  }
}
