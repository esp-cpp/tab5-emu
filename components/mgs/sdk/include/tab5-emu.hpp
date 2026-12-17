// The Tab5's API, as much of it as the PlayStation games' glue uses (MGS's
// ../src, TPM's ../../tpm/src), for their emulator-SDK core builds: compat's BoxEmu (emu-sdk's compat layer), the
// game's arena in the core's scratch block, and fills on the board's 2D
// engine (emu::sdk::video::fill16).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "box-emu.hpp"
#include "emu/sdk.hpp"
#include "esp_heap_caps.h"

class Tab5Emu {
public:
  static Tab5Emu &get() {
    static Tab5Emu emu;
    return emu;
  }

  /// The core's scratch block (set by the core when the game starts)
  void set_scratch(uint8_t *block, size_t bytes) {
    scratch_ = block;
    scratch_size_ = block ? bytes : 0;
  }
  /// The Tab5's ROM arena: here the scratch block, when it is big enough
  uint8_t *rom_arena(size_t bytes) const { return bytes <= scratch_size_ ? scratch_ : nullptr; }

  bool fill16(void *base, size_t stride, size_t rows, size_t x, size_t y, size_t w, size_t h, uint16_t c) {
    return emu::sdk::video::fill16(base, stride, rows, x, y, w, h, c);
  }
  /// Whether the board fills (a small fill, checked, the first time)
  bool fill16_ready() {
    if (fill_checked_) {
      return fill_works_;
    }
    fill_checked_ = true;
    // (as the game's VRAM is: a PSRAM cache line aligned, rows of 128 bytes)
    constexpr size_t kW = 64, kH = 8;
    auto *img = static_cast<uint16_t *>(emu::sdk::memory::alloc(kW * kH * 2, emu::sdk::memory::Kind::Psram, 128));
    if (img) {
      memset(img, 0, kW * kH * 2);
      fill_works_ = emu::sdk::video::fill16(img, kW, kH, 4, 2, 8, 4, 0xF800) && img[2 * kW + 4] == 0xF800 &&
                    img[0] == 0;
      emu::sdk::memory::free(img);
    }
    return fill_works_;
  }

  /// PSX BGR555 (bit 15 ignored) to RGB565, n pixels (the firmware's is on
  /// the P4's vector extension: the same values)
  static void bgr555_to_rgb565(const uint16_t *src, uint16_t *dst, size_t n) {
    for (size_t i = 0; i < n; i++) {
      const unsigned v = src[i], r = v & 0x1F, g = (v >> 5) & 0x1F, b = (v >> 10) & 0x1F;
      dst[i] = static_cast<uint16_t>((r << 11) | (((g << 1) | (g >> 4)) << 5) | b);
    }
  }

  // compat's BoxEmu, for the rest
  size_t play_audio(const uint8_t *data, size_t bytes) { return BoxEmu::get().play_audio(data, bytes); }
  void audio_sample_rate(int hz) { BoxEmu::get().audio_sample_rate(hz); }
  void audio_max_wait_ms(int ms) { BoxEmu::get().audio_max_wait_ms(ms); }
  uint8_t *frame_buffer0() const { return BoxEmu::get().frame_buffer0(); }
  uint8_t *frame_buffer1() const { return BoxEmu::get().frame_buffer1(); }
  void palette(const uint16_t *pal, size_t count = 256) { BoxEmu::get().palette(pal, count); }
  void native_size(size_t w, size_t h, int pitch = -1) { BoxEmu::get().native_size(w, h, pitch); }
  void push_frame(const void *frame) { BoxEmu::get().push_frame(frame); }
  GamepadState gamepad_state() const { return BoxEmu::get().gamepad_state(); }
  bool usb_gamepad_present() const { return emu::sdk::input::devices() & emu::sdk::input::kSticks; }
  BoxEmu::GamepadAxes gamepad_axes() const { return BoxEmu::get().gamepad_axes(); }

private:
  uint8_t *scratch_{nullptr};
  size_t scratch_size_{0};
  bool fill_checked_{false};
  bool fill_works_{false};
};
