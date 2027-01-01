// A PC (hchunhui/tiny386: an i386 / i486 / Pentium-class PC with SeaBIOS,
// VGA with Bochs VBE, IDE disks and CD-ROMs, a Sound Blaster 16 and an
// AdLib, a PS/2 keyboard and mouse) as an emulator-SDK core: pc.core. The
// ROM is the machine's ini file (<name>.pc, tiny386's format: its BIOS, disk
// and CD images, memory, CPU; paths relative to its folder), a Windows 95
// install say. The machine runs on a task of its own on the first CPU; the
// VGA draws its frames, the sound devices play and the disks are written on
// tasks on the second.
// Its platform layer is pc_glue.c; this file is the firmware's side: frames,
// sound, input (a USB keyboard and mouse; the touch screen as a trackpad;
// the game pad as a mouse), pause, reset.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "emu/fast.h"
#include "emu/sdk.hpp"
#include "pc_sdk.h"

namespace sdk = emu::sdk;

// the recompiler's counts (tiny386's fast/fast_jit.h)
struct JitStats {
  unsigned long blocks, uops, bytes, calls, ran, flushes, pd_flushes;
};
extern "C" const JitStats *jit_stats(void);
extern "C" bool jit_worker(void);
// its disks' writes, which another task puts on the card (tiny386's ide.h)
extern "C" int ide_behind_start(void (*wake)(void), void (*nap)(void));
extern "C" int ide_behind_work(void);
extern "C" int ide_behind_again(void);
extern "C" int ide_behind_end(void);

namespace {

constexpr int kMaxWidth = 1024, kMaxHeight = 768;
// the most pixels the firmware's pause menu takes for its picture (JK's 640x480): a bigger screen's (800x600) it
// refused, and the menu showed black
constexpr int kSnapshotMostPixels = 640 * 480;
constexpr int kRate = 44100;
constexpr int kAudioChunk = 256; // stereo frames a mixer call (tiny386's MIXER_BUF_LEN 512)
constexpr uint32_t kScratchBytes = 18u << 20; // (the guest's RAM and VGA RAM: 16 MB + 2 MB)
constexpr uint32_t kMachineStack = 32 * 1024;
constexpr uint32_t kDiskStack = 6 * 1024;
constexpr int64_t kInputPeriodUs = 5000;

// ---------------------------------------------------------------------------
// the machine's heap and files: tiny386 has no teardown, so what it
// allocates and opens is kept track of here and goes with the game
// ---------------------------------------------------------------------------

struct Block {
  Block *prev, *next;
  size_t bytes;
  uint32_t reserved; // (16 bytes: the allocation stays 16-aligned)
};
Block g_blocks = {&g_blocks, &g_blocks, 0, 0};
EMU_SDK_FAST_DATA sdk::sync::Spinlock g_heap_lock = sdk::sync::kSpinlockFree;

void free_all_blocks() {
  sdk::sync::critical_enter(&g_heap_lock);
  Block *b = g_blocks.next;
  g_blocks.next = g_blocks.prev = &g_blocks;
  sdk::sync::critical_exit(&g_heap_lock);
  while (b != &g_blocks) {
    Block *next = b->next;
    sdk::memory::free(b);
    b = next;
  }
}

void *g_jit_code = nullptr;       // (the recompiler's code memory: pc_sdk.h's jit_code_alloc)
bool g_jit_in_scratch = false;    // (g_jit_code is in the scratch block, not the heap's)
constexpr size_t kJitHeapBytes = 384u << 10; // (the recompiler's code from the heap, when the scratch block is full)

// Fetching ahead in the recompiler's code: the P4's L2 cache can load the line after a missed one by itself, in
// an address range ("autoload"; nothing else uses it, and it is off after a reset). That code runs mostly
// straight on: about 3 % fewer cycles. (The L1 instruction cache's own autoload brought nothing.)
// CACHE_L2_CACHE_AUTOLOAD_CTRL_REG (bit 0: on; bit 1: idle; bits 3-4: 0, at a miss; bit 8: the first range),
// then the first range's address and size.
volatile uint32_t *const g_ahead = reinterpret_cast<volatile uint32_t *>(0x3FF102B4);
constexpr uint32_t kAheadOn = 1u | 1u << 8, kAheadIdle = 2;
bool g_ahead_used = false;

void ahead_stop() {
  if (g_ahead_used) {
    g_ahead[0] = g_ahead[0] & ~1u;
    while (!(g_ahead[0] & kAheadIdle)) {
    }
  }
}
void ahead_go() {
  if (g_ahead_used) {
    g_ahead[0] = kAheadOn;
  }
}
void ahead_range(void *code, size_t bytes) {
  // (short of the end: never a line past the memory)
  const uint32_t from = (reinterpret_cast<uint32_t>(code) + 127) & ~127u;
  const uint32_t to = (reinterpret_cast<uint32_t>(code) + static_cast<uint32_t>(bytes) - 512) & ~127u;
  g_ahead[1] = from;
  g_ahead[2] = to - from;
  g_ahead_used = true;
  ahead_go();
}

constexpr int kMaxFiles = 16;
FILE *g_files[kMaxFiles];
EMU_SDK_FAST_DATA sdk::sync::Spinlock g_file_lock = sdk::sync::kSpinlockFree;

void close_all_files() {
  for (auto &f : g_files) {
    if (f) {
      fclose(f);
      f = nullptr;
    }
  }
}

// ---------------------------------------------------------------------------
// state shared by the firmware's task and the machine's, video and sound tasks
// ---------------------------------------------------------------------------

struct State {
  std::string ini;
  sdk::task::Task *machine = nullptr, *video = nullptr, *sound = nullptr, *recompiler = nullptr, *disk = nullptr;
  std::atomic<bool> stop{false}, paused{false}, parked{false}, ended{false}, reset{false}, disk_stop{false};
  sdk::sync::Semaphore *disk_work = nullptr; // (a write waits)
  bool end_reported = false;
  int width = 0, height = 0;
  std::atomic<bool> any_frame{false};
  int16_t *audio = nullptr; // (the sound task's: kAudioChunk frames)
  uint16_t *snapshot = nullptr; // (frame()'s smaller picture, a screen bigger than kSnapshotMostPixels)
  PgluePicture pic{}; // (the frame shown last)
  sdk::sync::Spinlock pic_lock = sdk::sync::kSpinlockFree;
  bool snapshot_in_heap = false;
};
State *g = nullptr;

// half the picture's size, each pixel the average of 2x2 (RGB565)
template <typename Pixel, typename Colour>
void half_size(const Pixel *src, int pitch, int out_w, int out_h, Colour colour, uint16_t *out) {
  for (int y = 0; y < out_h; y++) {
    const Pixel *a = src + size_t(2 * y) * pitch, *b = a + pitch;
    for (int x = 0; x < out_w; x++, a += 2, b += 2) {
      const uint32_t p = colour(a[0]), q = colour(a[1]), r = colour(b[0]), t = colour(b[1]);
      const uint32_t red = ((p >> 11) + (q >> 11) + (r >> 11) + (t >> 11)) >> 2;
      const uint32_t green = (((p >> 5) & 63) + ((q >> 5) & 63) + ((r >> 5) & 63) + ((t >> 5) & 63)) >> 2;
      const uint32_t blue = ((p & 31) + (q & 31) + (r & 31) + (t & 31)) >> 2;
      *out++ = static_cast<uint16_t>(red << 11 | green << 5 | blue);
    }
  }
}

// ---------------------------------------------------------------------------
// input
// ---------------------------------------------------------------------------

// USB HID usage -> Linux's input key code (what tiny386's PS/2 keyboard takes)
uint8_t hid_to_linux(int usage) {
  static const uint8_t letters[26] = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
                                      49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};
  if (usage >= 0x04 && usage <= 0x1D) {
    return letters[usage - 0x04];
  }
  if (usage >= 0x1E && usage <= 0x27) {
    return static_cast<uint8_t>(2 + usage - 0x1E); // 1 ... 9, 0
  }
  if (usage >= 0x3A && usage <= 0x43) {
    return static_cast<uint8_t>(59 + usage - 0x3A); // F1 ... F10
  }
  switch (usage) {
  case 0x28: return 28;  // Enter
  case 0x29: return 1;   // Escape
  case 0x2A: return 14;  // Backspace
  case 0x2B: return 15;  // Tab
  case 0x2C: return 57;  // Space
  case 0x2D: return 12;  // -
  case 0x2E: return 13;  // =
  case 0x2F: return 26;  // [
  case 0x30: return 27;  // ]
  case 0x31: return 43;  // backslash
  case 0x32: return 43;  // (non-US #)
  case 0x33: return 39;  // ;
  case 0x34: return 40;  // '
  case 0x35: return 41;  // `
  case 0x36: return 51;  // ,
  case 0x37: return 52;  // .
  case 0x38: return 53;  // /
  case 0x39: return 58;  // Caps Lock
  case 0x44: return 87;  // F11
  case 0x45: return 88;  // F12
  case 0x46: return 99;  // Print Screen
  case 0x47: return 70;  // Scroll Lock
  case 0x48: return 119; // Pause
  case 0x49: return 110; // Insert
  case 0x4A: return 102; // Home
  case 0x4B: return 104; // Page Up
  case 0x4C: return 111; // Delete
  case 0x4D: return 107; // End
  case 0x4E: return 109; // Page Down
  case 0x4F: return 106; // Right
  case 0x50: return 105; // Left
  case 0x51: return 108; // Down
  case 0x52: return 103; // Up
  case 0x53: return 69;  // Num Lock
  case 0x54: return 98;  // keypad /
  case 0x55: return 55;  // keypad *
  case 0x56: return 74;  // keypad -
  case 0x57: return 78;  // keypad +
  case 0x58: return 96;  // keypad Enter
  case 0x59: return 79;  // keypad 1
  case 0x5A: return 80;  // keypad 2
  case 0x5B: return 81;  // keypad 3
  case 0x5C: return 75;  // keypad 4
  case 0x5D: return 76;  // keypad 5
  case 0x5E: return 77;  // keypad 6
  case 0x5F: return 71;  // keypad 7
  case 0x60: return 72;  // keypad 8
  case 0x61: return 73;  // keypad 9
  case 0x62: return 82;  // keypad 0
  case 0x63: return 83;  // keypad .
  case 0x64: return 86;  // (non-US backslash)
  case 0x65: return 127; // Menu
  case 0xE0: return 29;  // Left Ctrl
  case 0xE1: return 42;  // Left Shift
  case 0xE2: return 56;  // Left Alt
  case 0xE3: return 125; // Left Windows
  case 0xE4: return 97;  // Right Ctrl
  case 0xE5: return 54;  // Right Shift
  case 0xE6: return 100; // Right Alt
  case 0xE7: return 126; // Right Windows
  default: return 0;
  }
}

enum : int { kLeft = 1, kRight = 2, kMiddle = 4 };

// A finger still for this long after it came down is the left button, held
// (one that leaves sooner: a tap, a click). What is timed by hand, as Golf's
// swing, begins this much late; but a slow, careful move of the pointer must
// not press the button
constexpr int64_t kHoldUs = 200000;
constexpr int kHoldStill = 5; // (the picture's pixels from where it came down: 0.6 mm)
constexpr int kTapStill = 10; // (a finger rolls as it leaves)
// A finger is never quite still, and each report of the mouse costs Windows 95
// with a program as Golf 15 to 20 ms, however small it is: with a trembling
// finger, the swing it held lagged behind. So the pointer is on a leash: it
// stays while the finger is within kHoldStill of where it came down, and then
// goes with it, this many pixels behind
constexpr int kLeash = 2;

struct Input {
  sdk::input::Keyboard keyboard{};
  int usb_buttons = 0;
  // the touch screen as a trackpad: a finger's moves move the pointer; a tap
  // clicks (two fingers: the right button); a finger held still a moment
  // and then moved drags with the left button
  struct {
    bool down = false;
    int16_t x = 0, y = 0;   // (the end of the leash: what the pointer went with)
    int16_t x0 = 0, y0 = 0; // (where it came down)
    int travel = 0;         // (the farthest it was from there)
    int fingers = 0;
    int64_t since = 0;
    bool drag = false;
  } pad_touch;
  int touch_buttons = 0;
  int64_t click_until = 0; // (a tap's click: the button up again then)
  int click_button = 0;
  // the game pad: the d-pad / left stick moves the pointer (faster the longer),
  // A the left button, B the right one, X Enter, Y Escape
  float speed = 0, carry_x = 0, carry_y = 0;
  int pad_buttons = 0;
  bool pad_x = false, pad_y = false;
  int last_buttons = 0;
  int64_t last_us = 0;
};
Input g_in;

float axis(int16_t v) {
  const float f = std::clamp(v / 32767.0f, -1.0f, 1.0f);
  constexpr float dead = 0.15f;
  return std::fabs(f) < dead ? 0.0f : (f - std::copysign(dead, f)) / (1.0f - dead);
}

void key(int linux_code, bool down) {
  if (linux_code) {
    pglue_key(linux_code, down ? 1 : 0);
  }
}

void poll_input() {
  using sdk::Button;
  const int64_t now = sdk::timer::now_us();
  const float dt = g_in.last_us ? std::min<float>((now - g_in.last_us) / 1e6f, 0.1f) : 0.0f;
  g_in.last_us = now;
  const uint32_t devices = sdk::input::devices();
  int dx = 0, dy = 0, dz = 0;

  // the keyboard: its changes as key presses and releases
  const auto kb = (devices & sdk::input::kKeyboard) ? sdk::input::keyboard() : sdk::input::Keyboard{};
  for (int i = 0; i < 32; i++) {
    uint8_t changed = kb.keys[i] ^ g_in.keyboard.keys[i];
    while (changed) {
      const int bit = __builtin_ctz(changed);
      changed &= changed - 1;
      key(hid_to_linux(i * 8 + bit), (kb.keys[i] >> bit) & 1);
    }
  }
  g_in.keyboard = kb;

  // the USB mouse
  if (devices & sdk::input::kMouse) {
    const auto m = sdk::input::take_mouse();
    dx += m.dx;
    dy += m.dy;
    dz -= m.wheel; // (PS/2: positive towards the player)
    g_in.usb_buttons = m.buttons & 7;
  } else {
    g_in.usb_buttons = 0;
  }

  // the touch screen, as a trackpad (in the frame's pixels)
  const auto t = sdk::input::touch(false);
  auto &tp = g_in.pad_touch;
  auto pull = [](int finger, int16_t &end) {
    const int d = finger - end;
    const int m = d > kLeash ? d - kLeash : d < -kLeash ? d + kLeash : 0;
    end += m;
    return m;
  };
  if (t.fingers > 0) {
    if (!tp.down) {
      tp = {};
      tp.down = true;
      tp.x = tp.x0 = t.x;
      tp.y = tp.y0 = t.y;
      tp.since = now;
    }
    tp.fingers = std::max<int>(tp.fingers, t.fingers);
    tp.travel = std::max({tp.travel, std::abs(t.x - tp.x0), std::abs(t.y - tp.y0)});
    if (!tp.drag && tp.fingers == 1 && tp.travel < kHoldStill && now - tp.since > kHoldUs) {
      tp.drag = true; // (held still: the button down, a drag)
      g_in.touch_buttons = kLeft;
    }
    if (tp.travel >= kHoldStill) {
      dx += pull(t.x, tp.x);
      dy += pull(t.y, tp.y);
    }
  } else if (tp.down) {
    if (tp.drag) {
      g_in.touch_buttons = 0;
    } else if (tp.travel < kTapStill) {
      g_in.click_button = tp.fingers >= 2 ? kRight : kLeft; // a tap: a click
      g_in.click_until = now + 60000;
    }
    tp = {};
  }
  int click = 0;
  if (g_in.click_button) {
    if (now < g_in.click_until) {
      click = g_in.click_button;
    } else {
      g_in.click_button = 0;
    }
  }

  // the game pad
  const auto pad = sdk::input::pad_buttons();
  float vx = 0, vy = 0;
  if (devices & sdk::input::kSticks) {
    const auto s = sdk::input::sticks();
    vx = axis(s.lx);
    vy = axis(s.ly);
  }
  vx += (pad[Button::Right] ? 1.0f : 0.0f) - (pad[Button::Left] ? 1.0f : 0.0f);
  vy += (pad[Button::Down] ? 1.0f : 0.0f) - (pad[Button::Up] ? 1.0f : 0.0f);
  if (vx != 0 || vy != 0) {
    // (60 px/s, up to 400 px/s after a second)
    g_in.speed = std::min(g_in.speed + dt * 340.0f, 400.0f);
    g_in.carry_x += std::clamp(vx, -1.0f, 1.0f) * std::max(g_in.speed, 60.0f) * dt;
    g_in.carry_y += std::clamp(vy, -1.0f, 1.0f) * std::max(g_in.speed, 60.0f) * dt;
    const int ix = static_cast<int>(g_in.carry_x), iy = static_cast<int>(g_in.carry_y);
    g_in.carry_x -= ix;
    g_in.carry_y -= iy;
    dx += ix;
    dy += iy;
  } else {
    g_in.speed = 0;
    g_in.carry_x = g_in.carry_y = 0;
  }
  g_in.pad_buttons = (pad[Button::A] ? kLeft : 0) | (pad[Button::B] ? kRight : 0);
  if (pad[Button::X] != g_in.pad_x) {
    g_in.pad_x = pad[Button::X];
    key(28, g_in.pad_x); // Enter
  }
  if (pad[Button::Y] != g_in.pad_y) {
    g_in.pad_y = pad[Button::Y];
    key(1, g_in.pad_y); // Escape
  }

  const int buttons = g_in.usb_buttons | g_in.touch_buttons | g_in.pad_buttons | click;
  if (dx || dy || dz || buttons != g_in.last_buttons) {
    g_in.last_buttons = buttons;
    pglue_mouse(std::clamp(dx, -255, 255), std::clamp(dy, -255, 255), std::clamp(dz, -8, 8), buttons);
  }
}

void release_input() {
  // (what was held when the pause menu opened: let go)
  for (int i = 0; i < 32; i++) {
    for (int bit = 0; bit < 8; bit++) {
      if ((g_in.keyboard.keys[i] >> bit) & 1) {
        key(hid_to_linux(i * 8 + bit), false);
      }
    }
  }
  if (g_in.pad_x) key(28, false);
  if (g_in.pad_y) key(1, false);
  const bool any = g_in.last_buttons != 0;
  g_in = {};
  if (any) {
    pglue_mouse(0, 0, 0, 0);
  }
}

// ---------------------------------------------------------------------------
// the end of a program that ran in place of Windows' desktop (pglue_no_desktop()):
// Windows stays, with nothing on its screen. Then it is shut down as a person
// does it, by Ctrl+Alt+Del's "Shut Down", and the game ends when Windows is
// down. If it doesn't go down, that is tried again, up to 4 times, when its
// screen is empty as before: a running Windows is never switched off here
// ---------------------------------------------------------------------------

class ProgramEnd {
public:
  void arm() {
    *this = {};
    armed_ = pglue_no_desktop() != 0;
  }
  /// What it knows, for a PC that is kept as it is (pglue_end())
  struct Kept {
    uint8_t no_desktop, known;
    uint16_t empty;
    int32_t shown;
    uint8_t going_down, reserved[3];
  };
  Kept keep() const {
    return {static_cast<uint8_t>(pglue_no_desktop()), known_, empty_, shown_, armed_ && step_ == Step::Off, {}};
  }
  /// It goes on. (Before Windows took "Shut Down", it looks again from the beginning)
  void arm(const Kept &was) {
    pglue_set_no_desktop(was.no_desktop);
    arm();
    known_ = was.known != 0;
    empty_ = was.empty;
    shown_ = was.shown;
    if (armed_ && was.going_down) {
      step_ = Step::Off;
    }
  }
  /// At Windows' window: the player's buttons are not for it (Start and Select,
  /// for the pause menu, would close it). But they are for what Windows may ask
  /// after that
  bool busy() const { return armed_ && step_ != Step::Watch && step_ != Step::Off; }
  void poll(int64_t now) {
    if (!armed_ || now < next_) {
      return;
    }
    switch (step_) {
    case Step::Watch:
      if (gone(at_rest(now))) {
        psdk_print(0, "PC: the program ended: shutting Windows down");
        release_input();
        go(Step::Keys, now);
      }
      break;
    case Step::Keys: {
      static constexpr Key keys[] = {{kCtrl, 1}, {kAlt, 1}, {kDelete, 1}, {kDelete, 0}, {kAlt, 0}, {kCtrl, 0}};
      if (press(keys, std::size(keys), now)) {
        go(Step::Window, now + 1000000);
      }
      break;
    }
    case Step::Window: { // its window ("Close Program") is there, in the middle of the empty screen, and has waited
                         // for 1.5 s (keys that come sooner may be lost)
      const bool calm = at_rest(now);
      calm_ = calm && window() ? calm_ + 1 : 0;
      if (calm_ == 3) {
        go(Step::ShutDown, now);
      } else if (++polls_ == 30) {
        give_up("it did not answer");
      }
      break;
    }
    case Step::ShutDown: { // from its list past "End Task" to "Shut Down" (whose letter is another in each language).
                           // Ctrl and Alt are let go once more: Windows misses that now and then, while it makes
                           // its window (1 time in 10), and every key after it would be one with Ctrl and Alt
      static constexpr Key keys[] = {{kAlt, 0}, {kCtrl, 0}, {kTab, 1}, {kTab, 0}, {kTab, 1}, {kTab, 0}, {kSpace, 1}, {kSpace, 0}};
      if (press(keys, std::size(keys), now)) {
        go(Step::Off, now);
      }
      break;
    }
    case Step::Off: // it switches the PC off (the game ends by that), or says that a person may, back in real mode
      next_ = now + 500000;
      calm_ = pglue_real_mode() ? calm_ + 1 : 0;
      polls_++;
      if (calm_ == 4) {
        psdk_print(0, "PC: the end: Windows is down");
        armed_ = false;
        g->ended = true;
      } else if (polls_ <= 8 && !window()) {
        polls_ = 9; // (its window went: it is shutting down)
      } else if (polls_ == 8) { // (the keys were lost: the window away, for another try)
        go(Step::Close, now);
      } else if (polls_ == 128) {
        give_up("it did not shut down");
      }
      break;
    case Step::Close: {
      static constexpr Key keys[] = {{kEscape, 1}, {kEscape, 0}};
      if (press(keys, std::size(keys), now)) {
        give_up("its window did not take the keys");
      }
      break;
    }
    }
  }

private:
  enum class Step : uint8_t { Watch, Keys, Window, ShutDown, Off, Close };
  // (Other: a text or a logo, no screen of Windows'; Window: something in the middle of an empty one)
  enum class Screen : uint8_t { Other, Empty, Window, Pictures };
  struct Key {
    uint8_t code, down;
  };
  // (Linux's key codes, as pglue_key() takes them)
  static constexpr uint8_t kEscape = 1, kTab = 15, kCtrl = 29, kAlt = 56, kSpace = 57, kDelete = 111;

  void go(Step step, int64_t when) {
    step_ = step;
    next_ = when;
    at_ = calm_ = polls_ = 0;
    looked_ = 0;
  }
  void give_up(const char *why) {
    psdk_print(1, "PC: Windows is still running: %s", why);
    armed_ = ++tries_ < 5;
    go(Step::Watch, next_); // (only from an empty screen: Ctrl+Alt+Del in its window would restart the PC)
  }
  /// Something is in the middle of Windows' empty screen
  bool window() const {
    uint16_t colour;
    return look(colour) == Screen::Window && colour == empty_;
  }
  /// Has the program ended? Windows' screen is empty, in its own colour: the
  /// first one it had, before the program's pictures. And the PC is at rest, for
  /// 5 s, or 20 s if the program has shown hardly anything (it may only be slow to
  /// start, or was an error's window). Not for a black one, which programs have
  /// too, nor with a wallpaper: then it is the player who ends the game
  bool gone(bool calm) {
    if (pglue_real_mode()) { // (the PC starts, perhaps again: after an installer)
      known_ = false;
      shown_ = calm_ = 0;
      return false;
    }
    uint16_t colour;
    const Screen screen = look(colour);
    if (screen == Screen::Empty && colour && !known_) {
      known_ = true;
      empty_ = colour;
    }
    shown_ += screen != Screen::Empty && (known_ || screen != Screen::Other); // (not Windows' own logo)
    calm_ = calm && screen == Screen::Empty && known_ && colour == empty_ ? calm_ + 1 : 0;
    return calm_ >= (shown_ >= 10 ? 10 : 40);
  }
  /// One key's change a call; true after the last
  bool press(const Key *keys, size_t count, int64_t now) {
    pglue_key(keys[at_].code, keys[at_].down);
    next_ = now + 40000;
    return ++at_ == static_cast<int>(count);
  }
  /// Asked every half second: was the CPU halted for most of it? (Not after a longer time: the game was paused)
  bool at_rest(int64_t now) {
    const uint32_t us = pglue_idle_us();
    const bool calm = looked_ && now - looked_ < 1000000 && us - idle_us_ > (now - looked_) * 6 / 10;
    idle_us_ = us;
    looked_ = now;
    next_ = now + 500000;
    return calm;
  }
  /// The picture at 1200 places: all of one colour (but for the pointer)?
  static Screen look(uint16_t &colour) {
    sdk::sync::critical_enter(&g->pic_lock);
    const PgluePicture pic = g->pic;
    sdk::sync::critical_exit(&g->pic_lock);
    if (!pic.pixels || pic.h < 480) {
      return Screen::Other;
    }
    const auto at = [&pic](int x, int y) {
      const size_t i = size_t(pic.h * (2 * y + 1) / 60) * pic.pitch + pic.w * (2 * x + 1) / 80;
      return pic.palette ? pic.palette[static_cast<const uint8_t *>(pic.pixels)[i]]
                         : static_cast<const uint16_t *>(pic.pixels)[i];
    };
    // (two corners: the pointer is in one at most)
    colour = at(0, 0) == at(39, 0) ? at(0, 0) : at(0, 29);
    int outside = 0, left = 40, right = -1, top = 30, bottom = -1;
    for (int y = 0; y < 30; y++) {
      for (int x = 0; x < 40; x++) {
        if (at(x, y) != colour) {
          left = std::min(left, x);
          right = std::max(right, x);
          top = std::min(top, y);
          bottom = std::max(bottom, y);
          outside += x < 6 || x >= 34 || y < 4 || y >= 26;
        }
      }
    }
    // (the pointer is 32 pixels at most, a minimized window 160 wide)
    return right - left < 3 && bottom - top < 3 ? Screen::Empty : outside <= 6 ? Screen::Window : Screen::Pictures;
  }

  Step step_ = Step::Watch;
  bool armed_ = false, known_ = false;
  uint16_t empty_ = 0; // Windows' empty screen, if known_
  int at_ = 0, calm_ = 0, polls_ = 0, shown_ = 0, tries_ = 0;
  uint32_t idle_us_ = 0;
  int64_t next_ = 0, looked_ = 0;
};
ProgramEnd g_program_end;

// ---------------------------------------------------------------------------
// the tasks
// ---------------------------------------------------------------------------

void machine_task(void *) {
  int64_t next_input = 0, next_yield = 0, next_report = sdk::timer::now_us() + 10000000;
  long last_count = pglue_instructions();
  unsigned long last_ran = jit_stats()->ran;
  int64_t last_report = sdk::timer::now_us();
  bool was_paused = false;
  while (!g->stop) {
    if (g->paused) {
      g->parked = true;
      was_paused = true;
      sdk::timer::sleep_us(5000);
      continue;
    }
    g->parked = false;
    if (was_paused) {
      was_paused = false;
      release_input();
    }
    if (g->reset.exchange(false)) {
      pglue_reset();
      g_program_end.arm();
    }
    for (int i = 0; i < 4; i++) {
      pglue_step();   // (PC_STEP_COUNT instructions, then the devices)
    }
    if (!g->recompiler) { // (no memory for its task: here, then)
      while (jit_worker()) {
      }
    }
    const int64_t now = sdk::timer::now_us();
    if (now >= next_input) {
      next_input = now + kInputPeriodUs;
      if (!g_program_end.busy()) {
        poll_input();
      }
      g_program_end.poll(now);
      if (pglue_powered_off() && !g->ended) {
        sdk::console::print(sdk::console::Level::Info, "PC: powered off");
        g->ended = true;
      }
    }
    if (now >= next_yield) {
      // (a moment for the other tasks of this CPU, and its idle task: 1 to 2 ms, so not often)
      next_yield = now + 250000;
      sdk::timer::sleep_us(1000);
    }
    if (now >= next_report) {
      const long count = pglue_instructions();
      const double secs = (now - last_report) / 1e6;
      const JitStats *j = jit_stats();
      sdk::console::print(sdk::console::Level::Info,
                          "PC: %.1f M instructions a second, %.0f%% recompiled (%lu blocks, %lu KB of code; flushed: code %lu, "
                          "blocks %lu)",
                          static_cast<double>(count - last_count) / secs / 1e6,
                          count > last_count ? 100.0 * static_cast<double>(j->ran - last_ran) / (count - last_count) : 0.0,
                          j->blocks, j->bytes >> 10, j->flushes, j->pd_flushes);
      last_count = count;
      last_ran = j->ran;
      last_report = now;
      next_report = now + 10000000;
    }
  }
}

// The recompiler, on the other CPU: the machine asks it for the code of blocks that ran often, and interprets them until
// it's there (tiny386's fast/fast_jit_async.h)
void recompiler_task(void *) {
  while (!g->stop) {
    if (g->paused || !jit_worker()) {
      sdk::timer::sleep_us(1000);
    }
  }
}

// The disks' writes, on the other CPU: the machine leaves them in memory and goes on, this task puts them on the card in
// their order (tiny386's ide.c). It goes on while the game is paused, and until the machine's task has ended: that one may
// wait for it
void disk_task(void *) {
  bool failing = false;
  while (!g->disk_stop) {
    if (ide_behind_work()) {
      if (failing) {
        failing = false;
        psdk_print(0, "PC: the card takes its disk's writes again");
      }
    } else if (!sdk::sync::take(g->disk_work, 1000000) && ide_behind_again() && !failing) {
      failing = true;
      psdk_print(1, "PC: the card doesn't take a write to its disk: tried again every second");
    }
  }
}
void disk_wake() { sdk::sync::give(g->disk_work); }
void disk_nap() { sdk::timer::sleep_us(1000); }

// the settings (kSettings), by their places
enum : uint32_t { kBusyFrames, kStartProgram, kKeepPc, kAfterCut, kLastShutdown };

// how many frames a second while the guest works: fewer are more speed for it (pglue_vga_step())
void apply_settings() {
  static constexpr int kPerSecond[] = {10, 15, 30};
  const int32_t v = sdk::settings::value(kBusyFrames);
  pglue_busy_frames(kPerSecond[v < 0 || v > 2 ? 1 : v]);
}

void video_task(void *) {
  while (!g->stop) {
    if (!g->paused && pglue_vga_step()) {
      // the frames are the guest's picture alone (its mode's size), not the whole frame buffer around it
      PgluePicture pic;
      pglue_picture(&pic);
      const PgluePicture was = g->pic;
      sdk::sync::critical_enter(&g->pic_lock);
      g->pic = pic;
      sdk::sync::critical_exit(&g->pic_lock);
      if (pic.w != was.w || pic.h != was.h || pic.pitch != was.pitch || pic.palette != was.palette) {
        sdk::video::wait_frame(200000); // (one of the old kind may still be on its way)
        sdk::video::palette(pic.palette, pic.palette ? 256 : 0);
        sdk::video::native_size(static_cast<uint32_t>(pic.w), static_cast<uint32_t>(pic.h), pic.pitch);
      }
      g->any_frame = true;
      sdk::video::push_frame(pic.pixels);
    }
    sdk::timer::sleep_us(4000);
  }
}

void sound_task(void *) {
  int pending = 0, offset = 0;
  while (!g->stop) {
    if (g->paused) {
      sdk::timer::sleep_us(10000);
      continue;
    }
    if (pending == 0) {
      pglue_audio(g->audio, kAudioChunk);
      pending = kAudioChunk;
      offset = 0;
    }
    const uint32_t played = sdk::audio::play(g->audio + 2 * offset, static_cast<uint32_t>(pending));
    if (played == 0) {
      sdk::timer::sleep_us(2000);
      continue;
    }
    offset += static_cast<int>(played);
    pending -= static_cast<int>(played);
  }
}

// ---------------------------------------------------------------------------
// the core
// ---------------------------------------------------------------------------

class PcCore final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    if (!game.rom_path || !*game.rom_path) {
      return sdk::Status::Unsupported;
    }
    if (!game.scratch || game.scratch_size < (8u << 20)) {
      sdk::console::print(sdk::console::Level::Error, "PC: %u bytes of memory, it needs 8 MB at least",
                          static_cast<unsigned>(game.scratch_size));
      return sdk::Status::NoMemory;
    }
    sdk::console::print(sdk::console::Level::Info, "PC: %u KB of scratch; PSRAM %u KB free, %u KB in one block",
                        static_cast<unsigned>(game.scratch_size >> 10),
                        static_cast<unsigned>(sdk::memory::free_bytes(sdk::memory::Kind::Psram) >> 10),
                        static_cast<unsigned>(sdk::memory::largest_free(sdk::memory::Kind::Psram) >> 10));
    g = new State;
    g->ini = game.rom_path;
    int width = kMaxWidth, height = kMaxHeight;
    const PglueStart how = {.start_program = static_cast<int>(sdk::settings::value(kStartProgram)),
                            .resume = static_cast<int>(sdk::settings::value(kKeepPc)),
                            .go_back = static_cast<int>(sdk::settings::value(kAfterCut)),
                            .last_shutdown = static_cast<int>(sdk::settings::value(kLastShutdown))};
    if (const int err = pglue_init(game.rom_path, &how, game.scratch, game.scratch_size, &width, &height); err != 0) {
      sdk::console::print(sdk::console::Level::Error, "PC: %s", pglue_error());
      cleanup();
      return err == -2 ? sdk::Status::NoMemory : sdk::Status::NotFound;
    }
    g->width = width;
    g->height = height;
    apply_settings();
    g->audio = static_cast<int16_t *>(sdk::memory::alloc(kAudioChunk * 4, sdk::memory::Kind::Psram, 0));
    if (!g->audio) {
      pglue_end(PGLUE_NOT_RUN, nullptr);
      cleanup();
      return sdk::Status::NoMemory;
    }
    sdk::video::native_size(static_cast<uint32_t>(width), static_cast<uint32_t>(height), width);
    sdk::video::palette(nullptr, 0);
    sdk::audio::sample_rate(kRate);
    sdk::input::set_touch_mode(sdk::input::TouchMode::Pointer);

    if (const void *kept = pglue_resumed()) {
      ProgramEnd::Kept was;
      memcpy(&was, kept, sizeof(was));
      g_program_end.arm(was);
    } else {
      g_program_end.arm();
    }
    g->recompiler = sdk::task::start("pc_recompiler", recompiler_task, nullptr, 4096, -1, 1, sdk::memory::Kind::Psram);
    if (!g->recompiler) {
      psdk_print(1, "PC: no task for the recompiler on the other CPU");
    }
    g->disk_work = sdk::sync::semaphore(1, 0);
    if (g->disk_work && ide_behind_start(disk_wake, disk_nap) == 0) {
      g->disk = sdk::task::start("pc_disk", disk_task, nullptr, kDiskStack, 0, 1, sdk::memory::Kind::Psram);
    }
    if (!g->disk) {
      ide_behind_end();
      psdk_print(1, "PC: no task for its disks' writes on the other CPU");
    }
    g->machine = sdk::task::start("pc", machine_task, nullptr, kMachineStack, 0, 0); // (it asks if there is a recompiler)
    g->video = sdk::task::start("pc_video", video_task, nullptr, 8192, 0, 1);
    g->sound = sdk::task::start("pc_sound", sound_task, nullptr, 4096, 1, 1);
    if (!g->machine || !g->video || !g->sound) {
      const bool ran = g->machine != nullptr;
      join_tasks();
      pglue_end(ran ? PGLUE_DROP : PGLUE_NOT_RUN, nullptr);
      cleanup();
      return sdk::Status::NoMemory;
    }
    return sdk::Status::Ok;
  }

  void run() noexcept override {
    if (g->ended && !g->end_reported) {
      g->end_reported = true;
      sdk::host::end_game(); // (the guest powered off)
    }
    sdk::timer::sleep_us(16000);
  }

  void reset() noexcept override { g->reset = true; }

  bool save_state(const char *) noexcept override { return false; }

  bool load_state(const char *) noexcept override { return false; }

  sdk::Frame frame() noexcept override {
    if (!g->any_frame) {
      return {};
    }
    // the picture shown (video_task)
    sdk::sync::critical_enter(&g->pic_lock);
    const PgluePicture pic = g->pic;
    sdk::sync::critical_exit(&g->pic_lock);
    const int width = pic.w, height = pic.h;
    if (!pic.palette && width == pic.pitch && width * height <= kSnapshotMostPixels) {
      return {static_cast<const uint16_t *>(pic.pixels), static_cast<uint16_t>(width), static_cast<uint16_t>(height),
              static_cast<uint32_t>(width)};
    }
    // a bigger one, one of 256 colours or one with a pitch (the menu takes neither): at half its size, in
    // memory of its own, for the largest picture (from what the scratch block has left after the recompiler's
    // code, else the heap; taken while the machine is parked: the recompiler may be taking its own)
    const int half_w = width / 2, half_h = height / 2;
    if (!g->snapshot) {
      if (!g->parked) {
        return {};
      }
      const size_t bytes = size_t(g->width / 2) * (g->height / 2) * 2;
      g->snapshot = static_cast<uint16_t *>(pglue_scratch_take(bytes));
      if (!g->snapshot) {
        g->snapshot = static_cast<uint16_t *>(sdk::memory::alloc(bytes, sdk::memory::Kind::Psram, 0));
        g->snapshot_in_heap = g->snapshot != nullptr;
      }
      if (!g->snapshot) {
        return {};
      }
    }
    if (const uint16_t *colours = pic.palette) {
      half_size(static_cast<const uint8_t *>(pic.pixels), pic.pitch, half_w, half_h,
                [colours](uint8_t i) { return colours[i]; }, g->snapshot);
    } else {
      half_size(static_cast<const uint16_t *>(pic.pixels), pic.pitch, half_w, half_h, [](uint16_t c) { return c; },
                g->snapshot);
    }
    return {g->snapshot, static_cast<uint16_t>(half_w), static_cast<uint16_t>(half_h), static_cast<uint32_t>(half_w)};
  }

  void settings_changed() noexcept override { apply_settings(); }

  void paused(bool on) noexcept override {
    if (on) {
      g->paused = true;
      for (int i = 0; i < 100 && !g->parked; i++) {
        sdk::timer::sleep_us(5000);
      }
    } else {
      g->paused = false;
    }
  }

  void stop() noexcept override {
    join_tasks();
    if (g->ended) {
      pglue_end(PGLUE_SHUT_DOWN, nullptr);
    } else if (sdk::settings::value(kKeepPc) && pglue_can_keep()) {
      // the PC as it is, for the next time (2.5 s)
      PgluePicture pic;
      pglue_picture_with("Saving, to continue here next time", &pic);
      if (pic.pixels) {
        sdk::video::wait_frame(200000);
        sdk::video::palette(pic.palette, pic.palette ? 256 : 0);
        sdk::video::native_size(static_cast<uint32_t>(pic.w), static_cast<uint32_t>(pic.h), pic.pitch);
        sdk::video::push_frame(pic.pixels);
      }
      release_input(); // (what is held now isn't held then)
      uint8_t kept[PGLUE_KEEP_BYTES] = {};
      const ProgramEnd::Kept is = g_program_end.keep();
      static_assert(sizeof(is) <= sizeof(kept));
      memcpy(kept, &is, sizeof(is));
      pglue_end(PGLUE_KEEP, kept);
    } else {
      pglue_end(PGLUE_DROP, nullptr);
    }
    cleanup();
  }

private:
  static void join_tasks() {
    g->stop = true;
    g->paused = false;
    for (auto *task : {&g->sound, &g->video, &g->recompiler, &g->machine}) {
      if (*task) {
        sdk::task::join(*task);
        *task = nullptr;
      }
    }
    if (g->disk) {
      g->disk_stop = true;
      disk_wake();
      sdk::task::join(g->disk);
      g->disk = nullptr;
      // (what still waits, here)
      if (const int missing = ide_behind_end()) {
        psdk_print(1, "PC: the card didn't take the last %d writes to its disk", missing);
      }
    }
    sdk::sync::destroy(g->disk_work);
    g->disk_work = nullptr;
  }

  static void cleanup() {
    if (!g) {
      return;
    }
    sdk::input::set_touch_mode(sdk::input::TouchMode::Gamepad);
    sdk::video::wait_frame(200000);
    sdk::memory::free(g->audio);
    if (g->snapshot_in_heap) {
      sdk::memory::free(g->snapshot);
    }
    ahead_stop();
    g_ahead_used = false;
    if (!g_jit_in_scratch) {
      sdk::memory::free(g_jit_code);
    }
    g_jit_code = nullptr;
    g_jit_in_scratch = false;
    close_all_files();
    free_all_blocks();
    g_in = {};
    delete g;
    g = nullptr;
  }
};

PcCore s_core;

const char *const kBusyChoices[] = {"10 a second", "15 a second", "30 a second"};
const char *const kAfterCutChoices[] = {"Keep the disk", "Go back"};
const sdk::settings::Setting kSettings[] = {
    {.key = "busy_frames",
     .label = "Picture while busy",
     .kind = sdk::settings::Kind::Choice,
     .default_value = 1,
     .min = 0,
     .max = 2,
     .step = 1,
     .choices = kBusyChoices,
     .choice_count = 3},
    // (the ini's [start] program; from the PC's next start on)
    {.key = "start_program",
     .label = "Start its program",
     .kind = sdk::settings::Kind::Toggle,
     .default_value = 1,
     .min = 0,
     .max = 1,
     .step = 1,
     .choices = nullptr,
     .choice_count = 0},
    // (the PC is kept as it is when the player quits, and goes on there at its next start)
    {.key = "keep_pc",
     .label = "Continue where it was",
     .kind = sdk::settings::Kind::Toggle,
     .default_value = 1,
     .min = 0,
     .max = 1,
     .step = 1,
     .choices = nullptr,
     .choice_count = 0},
    // (it was neither quit nor shut down: the disk with all that was written, as after a power cut; or as it was before that
    // session)
    {.key = "after_cut",
     .label = "After a sudden end",
     .kind = sdk::settings::Kind::Choice,
     .default_value = 0,
     .min = 0,
     .max = 1,
     .step = 1,
     .choices = kAfterCutChoices,
     .choice_count = 2},
    // (at the next start, once: off and on again for another time)
    {.key = "last_shutdown",
     .label = "Back to last shutdown",
     .kind = sdk::settings::Kind::Toggle,
     .default_value = 0,
     .min = 0,
     .max = 1,
     .step = 1,
     .choices = nullptr,
     .choice_count = 0},
};

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "pc",
    .version = PC_CORE_VERSION,
    .save_extension = "_pc.sav",
    // (the PC's 4:3 screen: its 640x480 and 800x600 fill it)
    .display_width = 800,
    .display_height = 600,
    .core = &s_core,
    .settings = kSettings,
    .setting_count = std::size(kSettings),
    .scratch_bytes = kScratchBytes,
    .per_game_settings = 1u << kStartProgram | 1u << kLastShutdown, // (each PC has its own program, or none, and disk)
};

} // namespace

// ---------------------------------------------------------------------------
// pc_sdk.h: what the glue (and tiny386) calls
// ---------------------------------------------------------------------------

extern "C" {

void psdk_print(int error, const char *fmt, ...) {
  char line[256];
  va_list args;
  va_start(args, fmt);
  vsnprintf(line, sizeof line, fmt, args);
  va_end(args);
  sdk::console::print(error ? sdk::console::Level::Error : sdk::console::Level::Info, "%s", line);
}

uint32_t psdk_uticks(void) { return static_cast<uint32_t>(sdk::timer::now_us()); }

// the recompiler's code memory (tiny386's fast/fast_jit.h): written and run at the same address (freed with
// the game: tiny386 has no teardown)
void *jit_code_alloc(size_t *bytes) {
  if (!g_jit_code) {
    // (from the scratch block if it has the room: PSRAM, which runs code where it's written; otherwise less,
    // from the heap)
    g_jit_code = pglue_scratch_take(*bytes);
    if (g_jit_code) {
      g_jit_in_scratch = true;
    } else {
      *bytes = std::min<size_t>(*bytes, kJitHeapBytes);
      g_jit_code = sdk::memory::alloc_code(*bytes, 64);
    }
    if (g_jit_code) {
      psdk_print(0, "PC: %u KB for the recompiler's code", static_cast<unsigned>(*bytes >> 10));
      ahead_range(g_jit_code, *bytes);
    }
  }
  if (!g_jit_code) {
    psdk_print(1, "PC: no %u KB for the recompiler's code: it runs without", static_cast<unsigned>(*bytes >> 10));
  }
  return g_jit_code;
}
void jit_code_sync(void *code, size_t bytes) {
  // (nothing may be on its way to the cache then: it could be the memory's old contents)
  ahead_stop();
  sdk::memory::sync_code(code, bytes);
  ahead_go();
}

void *psdk_malloc(size_t bytes) {
  auto *b = static_cast<Block *>(sdk::memory::alloc(sizeof(Block) + bytes, sdk::memory::Kind::Psram, 16));
  if (!b) {
    return nullptr;
  }
  b->bytes = bytes;
  sdk::sync::critical_enter(&g_heap_lock);
  b->prev = &g_blocks;
  b->next = g_blocks.next;
  g_blocks.next->prev = b;
  g_blocks.next = b;
  sdk::sync::critical_exit(&g_heap_lock);
  return b + 1;
}

void psdk_free(void *p) {
  if (!p) {
    return;
  }
  Block *b = static_cast<Block *>(p) - 1;
  sdk::sync::critical_enter(&g_heap_lock);
  b->prev->next = b->next;
  b->next->prev = b->prev;
  sdk::sync::critical_exit(&g_heap_lock);
  sdk::memory::free(b);
}

void *psdk_calloc(size_t count, size_t bytes) {
  const size_t total = count * bytes;
  void *p = psdk_malloc(total);
  if (p) {
    memset(p, 0, total);
  }
  return p;
}

void *psdk_realloc(void *p, size_t bytes) {
  if (!p) {
    return psdk_malloc(bytes);
  }
  void *q = psdk_malloc(bytes);
  if (q) {
    const Block *b = static_cast<Block *>(p) - 1;
    memcpy(q, p, std::min(b->bytes, bytes));
    psdk_free(p);
  }
  return q;
}

char *psdk_strdup(const char *s) {
  const size_t n = strlen(s) + 1;
  char *d = static_cast<char *>(psdk_malloc(n));
  if (d) {
    memcpy(d, s, n);
  }
  return d;
}

FILE *psdk_fopen(const char *path, const char *mode) {
  FILE *f = fopen(path, mode);
  if (!f) {
    return nullptr;
  }
  sdk::sync::critical_enter(&g_file_lock);
  for (auto &slot : g_files) {
    if (!slot) {
      slot = f;
      sdk::sync::critical_exit(&g_file_lock);
      return f;
    }
  }
  sdk::sync::critical_exit(&g_file_lock);
  fclose(f);
  psdk_print(1, "PC: too many files open (%s)", path);
  return nullptr;
}

int psdk_fclose(FILE *f) {
  sdk::sync::critical_enter(&g_file_lock);
  for (auto &slot : g_files) {
    if (slot == f) {
      slot = nullptr;
    }
  }
  sdk::sync::critical_exit(&g_file_lock);
  return fclose(f);
}

} // extern "C"

EMU_SDK_CORE(s_info)
