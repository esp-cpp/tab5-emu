// Quake (esp-cpp/quakegeneric: id Software's WinQuake, software rendered) as
// an emulator-SDK core: quake.core. The ROM is a marker file in the game's
// folder (<base>/id1/id1.quake; a mission pack's or mod's folder next to id1:
// -game), its name the game's saves' (pak0_1 would be every game's). The
// engine runs on a task of its own (it keeps ~130 KB of edge and surface lists
// on its stack), its hunk is the core's scratch block, and its platform layer
// is quake_glue.c; this file is the firmware's side: frames, sound (with the
// CD's music, quake_music.cpp), input (keyboard, mouse, game pad, touch
// controls) and the save states (Quake's own save games).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <strings.h>

#include "emu/fast.h"
#include "emu/sdk.hpp"
#include "quake_sdk.h"
extern "C" {
#include "quakekeys.h"
}

namespace sdk = emu::sdk;

namespace {

constexpr int kWidth = QUAKEGENERIC_RES_X, kHeight = QUAKEGENERIC_RES_Y;
constexpr uint32_t kHunkMinimum = 8u << 20; // (Quake's own minimum is 5.5 MB; maps need more)
constexpr uint32_t kEngineStack = 256 * 1024; // (Espressif's port: 200 KB)
constexpr int kRate = 22050;
constexpr int kRingFrames = 8192; // 0.37 s: more than Quake mixes ahead (0.1 s)
constexpr int kPlayChunk = 512;
constexpr size_t kMaxPath = 64; // (the marker's: Quake adds maps/..., saves' names, to its folder)

#define LV_SYMBOL_LEFT "\xEF\x81\x93"
#define LV_SYMBOL_RIGHT "\xEF\x81\x94"
#define LV_SYMBOL_PAUSE "\xEF\x81\x8C"

// ---------------------------------------------------------------------------
// the engine's heap: PSRAM blocks, each linked into a list, so that the ones
// the engine never frees (it expects its process to end) go with the game
// ---------------------------------------------------------------------------

struct Block {
  Block *prev, *next;
  size_t bytes;
  uint32_t reserved; // (16 bytes: the allocation stays 16-aligned)
};
Block g_blocks = {&g_blocks, &g_blocks, 0, 0};
// (a spinlock in internal RAM: its atomic operations on PSRAM cost far more)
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

// ---------------------------------------------------------------------------
// state shared by the firmware's task, the engine's and the sound task
// ---------------------------------------------------------------------------

// (Busy: the engine's task has it; None again, and request_done given, when
// it is done)
enum class Request { None, Save, Load, Reset, Busy };

struct State {
  std::string base_dir, game_dir;
  uint8_t *hunk = nullptr;
  uint32_t hunk_bytes = 0;
  sdk::task::Task *engine = nullptr, *sound = nullptr;
  sdk::sync::Semaphore *init_done = nullptr, *request_done = nullptr;
  std::atomic<bool> stop{false}, stop_sound{false}, paused{false}, parked{false}, release_keys{false};
  std::atomic<int> ended{0}; // 1: the player quit, -1: an error
  bool end_reported = false;
  int init_result = -1;
  // a save state request, for the engine's task (it runs between frames)
  std::atomic<Request> request{Request::None};
  std::string request_path;
  bool request_ok = false;
  // video
  uint16_t palette[256] = {};
  int64_t last_frame_us = 0;
  uint16_t *rgb565 = nullptr; // (frame(): screenshots, the pause menu's picture)
  bool any_frame = false;
  // sound
  int16_t *ring = nullptr;
  int16_t *mix = nullptr; // (the sound task's: kPlayChunk frames)
  std::atomic<int> play_pos{0};
  // the console's line being put together
  char line[512] = {};
  size_t line_len = 0;
};
State *g = nullptr;

// ---------------------------------------------------------------------------
// input: Quake key events from the keyboard, the mouse, the game pad and the
// touch controls; the sticks and the mouse for IN_Move
// ---------------------------------------------------------------------------

struct KeyEvent {
  int16_t key;
  int16_t down;
};
constexpr int kQueue = 128;
KeyEvent g_queue[kQueue];
int g_queue_head = 0, g_queue_tail = 0;

void push_key(int key, bool down) {
  const int next = (g_queue_tail + 1) % kQueue;
  if (next == g_queue_head || key <= 0) {
    return;
  }
  g_queue[g_queue_tail] = {static_cast<int16_t>(key), static_cast<int16_t>(down)};
  g_queue_tail = next;
}

// USB HID usage -> Quake key
int hid_key(int usage) {
  if (usage >= 0x04 && usage <= 0x1D) {
    return 'a' + (usage - 0x04);
  }
  if (usage >= 0x1E && usage <= 0x26) {
    return '1' + (usage - 0x1E);
  }
  if (usage >= 0x3A && usage <= 0x45) {
    return K_F1 + (usage - 0x3A);
  }
  switch (usage) {
  case 0x27: return '0';
  case 0x28: return K_ENTER;
  case 0x29: return K_ESCAPE;
  case 0x2A: return K_BACKSPACE;
  case 0x2B: return K_TAB;
  case 0x2C: return K_SPACE;
  case 0x2D: return '-';
  case 0x2E: return '=';
  case 0x2F: return '[';
  case 0x30: return ']';
  case 0x31: return '\\';
  case 0x33: return ';';
  case 0x34: return '\'';
  case 0x35: return '`';
  case 0x36: return ',';
  case 0x37: return '.';
  case 0x38: return '/';
  case 0x48: return K_PAUSE;
  case 0x49: return K_INS;
  case 0x4A: return K_HOME;
  case 0x4B: return K_PGUP;
  case 0x4C: return K_DEL;
  case 0x4D: return K_END;
  case 0x4E: return K_PGDN;
  case 0x4F: return K_RIGHTARROW;
  case 0x50: return K_LEFTARROW;
  case 0x51: return K_DOWNARROW;
  case 0x52: return K_UPARROW;
  case 0xE0: case 0xE4: return K_CTRL;
  case 0xE1: case 0xE5: return K_SHIFT;
  case 0xE2: case 0xE6: return K_ALT;
  default: return 0;
  }
}

// A control (a game pad's or the touch layout's button) that sends one key
// while held: which one it sent, so that its release lets go of that key
// even if a menu opened in between
struct Held {
  int key = 0;
  void set(bool on, int key_now) {
    if (on && !key) {
      key = key_now;
      push_key(key, true);
    } else if (!on && key) {
      push_key(key, false);
      key = 0;
    }
  }
};

// a held direction that repeats in the menus (Quake's menus move one step
// per key press)
struct Repeat {
  int key = 0;
  int64_t next_us = 0;
  void set(int key_now, int64_t now) {
    if (key_now != key) {
      if (key) {
        push_key(key, false);
      }
      key = key_now;
      if (key) {
        push_key(key, true);
        next_us = now + 400000;
      }
    } else if (key && now >= next_us) {
      // (a press again: Key_Event takes a held key's repeats only in the
      // console, not in the menus)
      push_key(key, false);
      push_key(key, true);
      next_us = now + 140000;
    }
  }
};

enum TouchButton : uint8_t { TB_FIRE, TB_JUMP, TB_WEAPON_PREV, TB_WEAPON_NEXT, TB_ESCAPE, TB_COUNT };
constexpr int kMoveStick = 0, kLookStick = 1;

const sdk::input::TouchLayout &touch_layout() {
  static const sdk::input::TouchLayout layout = [] {
    sdk::input::TouchLayout t{};
    t.size = sizeof t;
    t.num_sticks = 2;
    t.sticks[kMoveStick] = {.x0 = 0, .y0 = 140, .x1 = 560, .y1 = 720, .radius = 110, .rest_x = 200,
                            .rest_y = 545, .role = sdk::input::kStickMove, .reserved = 0, .label = "MOVE"};
    t.sticks[kLookStick] = {.x0 = 700, .y0 = 140, .x1 = 1110, .y1 = 720, .radius = 110, .rest_x = 905,
                            .rest_y = 545, .role = sdk::input::kStickLook, .reserved = 0, .label = "LOOK"};
    t.num_buttons = TB_COUNT + 1;
    auto button = [](int16_t x, int16_t y, int16_t r, const char *label, int8_t action = -1, int16_t hit = 0) {
      sdk::input::TouchButton b{};
      b.x = x;
      b.y = y;
      b.r = r;
      b.hit_r = hit;
      b.action = action;
      b.label = label;
      return b;
    };
    t.buttons[TB_FIRE] = button(1190, 455, 60, "FIRE");
    t.buttons[TB_JUMP] = button(1195, 612, 50, "JUMP");
    t.buttons[TB_WEAPON_PREV] = button(70, 60, 40, LV_SYMBOL_LEFT " W");
    t.buttons[TB_WEAPON_NEXT] = button(180, 60, 40, "W " LV_SYMBOL_RIGHT);
    t.buttons[TB_ESCAPE] = button(1110, 44, 30, "ESC");
    t.buttons[TB_COUNT] = button(1236, 44, 26, LV_SYMBOL_PAUSE, sdk::input::kTouchMenu, 56);
    return t;
  }();
  return layout;
}

struct Input {
  sdk::input::Keyboard keyboard{};
  uint8_t mouse_buttons = 0;
  int mouse_x = 0, mouse_y = 0;
  Held pad[14];
  Held touch[TB_COUNT];
  Repeat menu_dir;
  // Start is Escape when it is let go: not if Select was pressed with it
  // (Start + Select is the firmware's menu)
  bool start_down = false, start_select = false;
  float move_forward = 0, move_side = 0, look_x = 0, look_y = 0;
};
Input g_in;

float axis(int16_t v) {
  // -1..1 with a dead zone, rescaled past it
  const float f = std::clamp(v / 32767.0f, -1.0f, 1.0f);
  constexpr float dead = 0.15f;
  if (std::fabs(f) < dead) {
    return 0;
  }
  return (f - std::copysign(dead, f)) / (1.0f - dead);
}

void poll(bool menu) {
  using sdk::Button;
  const int64_t now = sdk::timer::now_us();
  const uint32_t devices = sdk::input::devices();

  // the keyboard: its changes as key events
  const auto kb = (devices & sdk::input::kKeyboard) ? sdk::input::keyboard() : sdk::input::Keyboard{};
  for (int i = 0; i < 32; i++) {
    uint8_t changed = kb.keys[i] ^ g_in.keyboard.keys[i];
    while (changed) {
      const int bit = __builtin_ctz(changed);
      changed &= changed - 1;
      push_key(hid_key(i * 8 + bit), (kb.keys[i] >> bit) & 1);
    }
  }
  g_in.keyboard = kb;

  // the mouse (its moves only in play: IN_Move takes them; in the menus
  // they would pile up for the game's first frame)
  if (devices & sdk::input::kMouse) {
    const auto m = sdk::input::take_mouse();
    if (menu) {
      g_in.mouse_x = g_in.mouse_y = 0;
    } else {
      g_in.mouse_x += m.dx;
      g_in.mouse_y += m.dy;
    }
    const uint8_t changed = m.buttons ^ g_in.mouse_buttons;
    for (int b = 0; b < 3; b++) {
      if (changed & (1u << b)) {
        push_key(K_MOUSE1 + b, (m.buttons >> b) & 1);
      }
    }
    g_in.mouse_buttons = m.buttons;
    for (int w = m.wheel; w > 0; w--) {
      push_key(K_MWHEELUP, true);
      push_key(K_MWHEELUP, false);
    }
    for (int w = m.wheel; w < 0; w++) {
      push_key(K_MWHEELDOWN, true);
      push_key(K_MWHEELDOWN, false);
    }
  } else if (g_in.mouse_buttons) {
    for (int b = 0; b < 3; b++) {
      if (g_in.mouse_buttons & (1u << b)) {
        push_key(K_MOUSE1 + b, false);
      }
    }
    g_in.mouse_buttons = 0;
  }

  // the game pad: in play, Quake's default binds' keys; in a menu, its
  // keys (Enter, Escape, the arrows)
  const auto pad = sdk::input::pad_buttons();
  const auto detail = sdk::input::pad();
  const bool sticks = (devices & sdk::input::kSticks) != 0;
  // (the d-pad alone where the pad tells it apart from the left stick)
  const bool hat = (detail.flags & sdk::input::kHat) != 0;
  auto dir = [&](Button b, int hat_bit) {
    return hat ? (detail.hat >> hat_bit) & 1 : (pad[b] && (menu || !sticks));
  };
  g_in.pad[0].set(pad[Button::A], menu ? K_ENTER : K_SPACE);           // jump
  g_in.pad[1].set(pad[Button::B], menu ? K_ESCAPE : K_CTRL);           // fire
  g_in.pad[2].set(pad[Button::X] && !menu, '/');                       // next weapon
  g_in.pad[3].set(pad[Button::Y] && !menu, K_AUX1);                    // previous weapon
  g_in.pad[4].set(pad[Button::R] && !menu, K_CTRL);                    // fire
  g_in.pad[5].set(pad[Button::L] && !menu, K_SPACE);                   // jump
  if (pad[Button::Start]) {                                             // Quake's menu
    g_in.start_select |= pad[Button::Select] != 0;
    g_in.start_down = true;
  } else if (g_in.start_down) {
    if (!g_in.start_select) {
      push_key(K_ESCAPE, true);
      push_key(K_ESCAPE, false);
    }
    g_in.start_down = g_in.start_select = false;
  }
  g_in.pad[7].set(pad[Button::Select] && !menu && !g_in.start_down, K_TAB); // the scores
  g_in.pad[8].set(dir(Button::Up, 0), K_UPARROW);
  g_in.pad[9].set(dir(Button::Down, 1), K_DOWNARROW);
  g_in.pad[10].set(dir(Button::Left, 2), K_LEFTARROW);
  g_in.pad[11].set(dir(Button::Right, 3), K_RIGHTARROW);
  float forward = 0, side = 0, look_x = 0, look_y = 0;
  if (sticks) {
    const auto s = sdk::input::sticks();
    forward = -axis(s.ly);
    side = axis(s.lx);
    look_x = axis(s.rx);
    look_y = axis(s.ry);
  }

  // the touch controls (shown while no game pad or keyboard is plugged in)
  const auto tc = sdk::input::touch_controls();
  auto touch_held = [&](int b) { return (tc.buttons >> b) & 1u; };
  g_in.touch[TB_FIRE].set(touch_held(TB_FIRE), menu ? K_ENTER : K_CTRL);
  g_in.touch[TB_JUMP].set(touch_held(TB_JUMP), menu ? K_ENTER : K_SPACE);
  g_in.touch[TB_WEAPON_PREV].set(touch_held(TB_WEAPON_PREV) && !menu, K_AUX1);
  g_in.touch[TB_WEAPON_NEXT].set(touch_held(TB_WEAPON_NEXT) && !menu, '/');
  g_in.touch[TB_ESCAPE].set(touch_held(TB_ESCAPE), K_ESCAPE);
  const auto &move = tc.sticks[kMoveStick];
  const auto &look = tc.sticks[kLookStick];
  if (move.active) {
    forward = -move.y / 32767.0f;
    side = move.x / 32767.0f;
  }
  if (look.active) {
    const float percent = static_cast<float>(sdk::input::touch_look_percent()) / 100.0f;
    look_x = look.x / 32767.0f * percent;
    look_y = look.y / 32767.0f * percent;
  }
  // in a menu, the move stick steps through it
  int menu_key = 0;
  if (menu && move.active) {
    const int x = move.x, y = move.y;
    if (std::abs(y) > 16000 && std::abs(y) >= std::abs(x)) {
      menu_key = y < 0 ? K_UPARROW : K_DOWNARROW;
    } else if (std::abs(x) > 16000) {
      menu_key = x < 0 ? K_LEFTARROW : K_RIGHTARROW;
    }
  }
  g_in.menu_dir.set(menu_key, now);

  g_in.move_forward = std::clamp(forward, -1.0f, 1.0f);
  g_in.move_side = std::clamp(side, -1.0f, 1.0f);
  g_in.look_x = look_x;
  g_in.look_y = look_y;
}

// ---------------------------------------------------------------------------
// the tasks
// ---------------------------------------------------------------------------

void engine_task(void *) {
  std::string base = g->base_dir;
  std::string game = g->game_dir;
  const char *argv[8];
  int argc = 0;
  argv[argc++] = "quake";
  argv[argc++] = "-basedir";
  argv[argc++] = base.c_str();
  // (a folder's name in any case: FAT's; the mission packs with their flag
  // alone, which adds their folder and has their own status bars: Scourge of
  // Armagon, Dissolution of Eternity)
  if (strcasecmp(game.c_str(), "hipnotic") == 0) {
    argv[argc++] = "-hipnotic";
  } else if (strcasecmp(game.c_str(), "rogue") == 0) {
    argv[argc++] = "-rogue";
  } else if (!game.empty() && strcasecmp(game.c_str(), "id1") != 0) {
    argv[argc++] = "-game";
    argv[argc++] = game.c_str();
  }
  argv[argc] = nullptr;
  g->init_result = qglue_init(argc, const_cast<char **>(argv), g->hunk, static_cast<int>(g->hunk_bytes));
  sdk::sync::give(g->init_done);
  if (g->init_result != 0) {
    qglue_shutdown();
    return;
  }
  double last = qsdk_seconds();
  while (!g->stop) {
    Request r = g->request.load();
    if (r != Request::None && r != Request::Busy && g->request.compare_exchange_strong(r, Request::Busy)) {
      const int result = r == Request::Save   ? qglue_save(g->request_path.c_str())
                         : r == Request::Load ? qglue_load(g->request_path.c_str())
                                              : (qglue_restart(), 1);
      if (result < 0) {
        sdk::console::print(sdk::console::Level::Error, "Quake: %s", qglue_error());
        g->ended = -1;
      }
      g->request_ok = result > 0;
      g->request = Request::None;
      sdk::sync::give(g->request_done);
    }
    if (g->release_keys.exchange(false)) {
      qglue_release_keys();
    }
    if (g->paused || g->ended) {
      g->parked = true;
      sdk::timer::sleep_us(5000);
      last = qsdk_seconds();
      continue;
    }
    g->parked = false;
    const double now = qsdk_seconds();
    const int result = qglue_frame(now - last);
    last = now;
    if (result != 0) {
      if (result < 0) {
        sdk::console::print(sdk::console::Level::Error, "Quake: %s", qglue_error());
      }
      g->ended = result;
    } else if (qsdk_seconds() - now < 0.002) {
      sdk::timer::sleep_us(1000); // (Quake caps itself at 72 fps: don't spin)
    }
  }
  // (the display done with the last frame: the engine frees its buffers)
  sdk::video::wait_frame(200000);
  qglue_shutdown();
}

void sound_task(void *) {
  // a chunk of the ring with the music mixed in (quake_music.cpp), and what
  // the firmware has not taken of it yet (the music goes on from there)
  int pending = 0, offset = 0;
  while (!g->stop_sound) {
    if (g->paused) {
      sdk::timer::sleep_us(10000);
      continue;
    }
    if (pending == 0) {
      const int pos = g->play_pos;
      pending = std::min(kPlayChunk, kRingFrames - pos);
      offset = 0;
      memcpy(g->mix, g->ring + 2 * pos, static_cast<size_t>(pending) * 4);
      // (taken: silence there, until the engine mixes it again, so a frame
      // slower than its 0.1 s mix-ahead plays that, not the ring's sound of
      // before; and the engine's DMA position past it, so that it mixes
      // after it, not into it)
      memset(g->ring + 2 * pos, 0, static_cast<size_t>(pending) * 4);
      g->play_pos = (pos + pending) % kRingFrames;
      qsdk_music_mix(g->mix, pending, kRate);
    }
    const uint32_t played = sdk::audio::play(g->mix + 2 * offset, static_cast<uint32_t>(pending));
    if (played == 0) {
      sdk::timer::sleep_us(2000);
      continue;
    }
    offset += static_cast<int>(played);
    pending -= static_cast<int>(played);
  }
}

std::string parent_dir(const std::string &path) {
  const size_t slash = path.rfind('/');
  return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

// ---------------------------------------------------------------------------
// the core
// ---------------------------------------------------------------------------

class QuakeCore final : public sdk::Core {
public:
  sdk::Status start(const sdk::LaunchInfo &game) noexcept override {
    if (!game.rom_path || !*game.rom_path) {
      return sdk::Status::Unsupported;
    }
    if (!game.scratch || game.scratch_size < kHunkMinimum) {
      sdk::console::print(sdk::console::Level::Error, "Quake: %u bytes of memory, it needs %u",
                          static_cast<unsigned>(game.scratch_size), static_cast<unsigned>(kHunkMinimum));
      return sdk::Status::NoMemory;
    }
    // (the engine keeps its paths, <base>/<game>/..., in 128-byte buffers)
    if (strlen(game.rom_path) > kMaxPath) {
      sdk::console::print(sdk::console::Level::Error, "Quake: the path %s is too long (at most %u characters)",
                          game.rom_path, static_cast<unsigned>(kMaxPath));
      return sdk::Status::Unsupported;
    }
    g = new State;
    // <base>/<game>/<game>.quake (a marker: its name is the saves')
    const std::string game_folder = parent_dir(game.rom_path);
    g->base_dir = parent_dir(game_folder);
    g->game_dir = game_folder.substr(game_folder.rfind('/') + 1);
    g->hunk = game.scratch;
    g->hunk_bytes = game.scratch_size;
    g->init_done = sdk::sync::semaphore(1, 0);
    g->request_done = sdk::sync::semaphore(1, 0);
    g->ring = static_cast<int16_t *>(sdk::memory::alloc(kRingFrames * 4, sdk::memory::Kind::Psram, 0));
    g->mix = static_cast<int16_t *>(sdk::memory::alloc(kPlayChunk * 4, sdk::memory::Kind::Psram, 0));
    if (!g->init_done || !g->request_done || !g->ring || !g->mix) {
      cleanup();
      return sdk::Status::Error;
    }
    memset(g->ring, 0, kRingFrames * 4);
    sdk::video::native_size(kWidth, kHeight, kWidth);
    sdk::video::palette(g->palette, 256);
    sdk::audio::sample_rate(kRate);
    sdk::input::set_touch_layout(touch_layout());
    sdk::input::set_touch_mode(sdk::input::TouchMode::Custom);

    g->engine = sdk::task::start("quake", engine_task, nullptr, kEngineStack, 0, 0, sdk::memory::Kind::Psram);
    if (!g->engine) {
      cleanup();
      return sdk::Status::Error;
    }
    sdk::sync::take(g->init_done, sdk::sync::kForever);
    if (g->init_result != 0) {
      sdk::console::print(sdk::console::Level::Error, "Quake: %s", qglue_error());
      sdk::task::join(g->engine);
      g->engine = nullptr;
      cleanup();
      return sdk::Status::Error;
    }
    g->sound = sdk::task::start("quake_sound", sound_task, nullptr, 4096, 1, 1);
    return sdk::Status::Ok;
  }

  void run() noexcept override {
    if (g->ended && !g->end_reported) {
      g->end_reported = true;
      sdk::host::end_game(); // (Quake's own Quit, or an error)
    }
    sdk::timer::sleep_us(16000);
  }

  void reset() noexcept override { request(Request::Reset, nullptr); }

  bool save_state(const char *path) noexcept override { return path && *path && request(Request::Save, path); }

  bool load_state(const char *path) noexcept override { return path && *path && request(Request::Load, path); }

  sdk::Frame frame() noexcept override {
    if (!g->any_frame) {
      return {};
    }
    if (!g->rgb565) {
      g->rgb565 = static_cast<uint16_t *>(
          sdk::memory::alloc(static_cast<size_t>(kWidth) * kHeight * 2, sdk::memory::Kind::Psram, 0));
      if (!g->rgb565) {
        return {};
      }
    }
    qglue_frame_rgb565(g->rgb565);
    return {g->rgb565, static_cast<uint16_t>(kWidth), static_cast<uint16_t>(kHeight), static_cast<uint32_t>(kWidth)};
  }

  void paused(bool on) noexcept override {
    if (on) {
      g->paused = true;
      // (until the engine is between frames: a level load may take a while)
      for (int i = 0; i < 100 && !g->parked; i++) {
        sdk::timer::sleep_us(5000);
      }
    } else {
      g->release_keys = true; // (what was held when the menu opened)
      g->paused = false;
    }
  }

  void stop() noexcept override {
    // (the sound first: while the engine shuts down, writing its config.cfg,
    // nothing would mix into the ring the sound task plays)
    g->stop_sound = true;
    if (g->sound) {
      sdk::task::join(g->sound);
      g->sound = nullptr;
    }
    g->stop = true;
    g->paused = false;
    if (g->engine) {
      sdk::task::join(g->engine);
      g->engine = nullptr;
    }
    cleanup();
  }

private:
  bool request(Request r, const char *path) {
    // (not while the engine still has one that timed out: it reads the path)
    if (!g || !g->engine || g->ended || g->request != Request::None) {
      return false;
    }
    while (sdk::sync::take(g->request_done, 0)) {
      // (the done of one that timed out)
    }
    g->request_path = path ? path : "";
    g->request_ok = false;
    g->request = r;
    if (!sdk::sync::take(g->request_done, 30u * 1000 * 1000)) {
      // (taken back if the engine never started it; else it finishes on its own)
      Request expected = r;
      g->request.compare_exchange_strong(expected, Request::None);
      return false;
    }
    return g->request_ok;
  }

  static void cleanup() {
    if (!g) {
      return;
    }
    sdk::input::set_touch_mode(sdk::input::TouchMode::Gamepad);
    sdk::video::wait_frame(200000);
    if (g->init_done) {
      sdk::sync::destroy(g->init_done);
    }
    if (g->request_done) {
      sdk::sync::destroy(g->request_done);
    }
    qsdk_music_shutdown(); // (the engine's and the sound task's done with it)
    sdk::memory::free(g->ring);
    sdk::memory::free(g->mix);
    sdk::memory::free(g->rgb565);
    free_all_blocks();
    delete g;
    g = nullptr;
  }
};

QuakeCore s_core;

const sdk::CoreInfo s_info = {
    .size = sizeof(sdk::CoreInfo),
    .sdk_version = sdk::kVersion,
    .name = "quake",
    .version = QUAKE_CORE_VERSION,
    .save_extension = "_quake.sav",
    .display_width = kWidth,
    .display_height = kHeight,
    .core = &s_core,
    .settings = nullptr,
    .setting_count = 0,
    .scratch_bytes = 12u << 20, // (the hunk: Quake's -mem 12; 16 left the firmware 1 MB of PSRAM)
    .per_game_settings = 0,
};

} // namespace

// ---------------------------------------------------------------------------
// quake_sdk.h: what the engine glue calls
// ---------------------------------------------------------------------------

extern "C" {

void qsdk_vprint(int error, const char *fmt, va_list args) {
  // whole lines to the console (the engine prints pieces)
  char piece[512];
  vsnprintf(piece, sizeof piece, fmt, args);
  for (const char *p = piece; *p; p++) {
    if (*p == '\n' || g->line_len + 1 >= sizeof g->line) {
      g->line[g->line_len] = 0;
      if (g->line_len) {
        sdk::console::print(error ? sdk::console::Level::Error : sdk::console::Level::Info, "%s", g->line);
      }
      g->line_len = 0;
      if (*p == '\n') {
        continue;
      }
    }
    g->line[g->line_len++] = *p == '\r' ? ' ' : *p;
  }
}

void qsdk_fatal(const char *why) { sdk::host::panic(why); }

double qsdk_seconds(void) { return static_cast<double>(sdk::timer::now_us()) / 1e6; }

void *qsdk_malloc(size_t bytes) {
  auto *b = static_cast<Block *>(sdk::memory::alloc(bytes + sizeof(Block), sdk::memory::Kind::Psram, 16));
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

void *qsdk_calloc(size_t count, size_t bytes) {
  const size_t total = count * bytes;
  void *p = qsdk_malloc(total);
  if (p) {
    memset(p, 0, total);
  }
  return p;
}

void qsdk_free(void *p) {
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

void *qsdk_realloc(void *p, size_t bytes) {
  if (!p) {
    return qsdk_malloc(bytes);
  }
  if (!bytes) {
    qsdk_free(p);
    return nullptr;
  }
  void *q = qsdk_malloc(bytes);
  if (q) {
    memcpy(q, p, std::min(bytes, (static_cast<Block *>(p) - 1)->bytes));
    qsdk_free(p);
  }
  return q;
}

void qsdk_frame(const uint8_t *pixels, const uint8_t *palette) {
  const int64_t now = sdk::timer::now_us();
  if (g->last_frame_us) {
    sdk::stats::frame_time(static_cast<uint64_t>(now - g->last_frame_us));
  }
  g->last_frame_us = now;
  if (g->paused || g->stop) {
    return; // (the pause menu has the screen)
  }
  // the display done with the previous frame: the engine draws the next one
  // into the buffer it showed before that
  sdk::video::wait_frame(200000);
  if (palette) {
    for (int i = 0; i < 256; i++) {
      g->palette[i] = sdk::rgb565(palette[3 * i], palette[3 * i + 1], palette[3 * i + 2]);
    }
    sdk::video::palette(g->palette, 256);
  }
  sdk::video::push_frame(pixels);
  g->any_frame = true;
}

int16_t *qsdk_sound_ring(int *frames, int *rate) {
  *frames = kRingFrames;
  *rate = kRate;
  return g->ring;
}

int qsdk_sound_position(void) { return g->play_pos; }

void qsdk_input_poll(int menu) { poll(menu != 0); }

int qsdk_input_key(int *down, int *key) {
  if (g_queue_head == g_queue_tail) {
    return 0;
  }
  *key = g_queue[g_queue_head].key;
  *down = g_queue[g_queue_head].down;
  g_queue_head = (g_queue_head + 1) % kQueue;
  return 1;
}

int qsdk_modal_wait(void) {
  while (true) {
    // (a save or load asked for meanwhile, the firmware's menu is up: not
    // inside the engine's frame)
    Request r = g->request.load();
    if (r != Request::None && r != Request::Busy && g->request.compare_exchange_strong(r, Request::Busy)) {
      g->request_ok = false;
      g->request = Request::None;
      sdk::sync::give(g->request_done);
    }
    if (!g->paused || g->stop) {
      break;
    }
    g->parked = true;
    sdk::timer::sleep_us(5000);
  }
  g->parked = false;
  sdk::timer::sleep_us(2000);
  return g->stop ? 1 : 0;
}

void qsdk_input_move(qsdk_move_t *move) {
  move->forward = g_in.move_forward;
  move->side = g_in.move_side;
  // full deflection: 220 degrees a second across, 150 up and down; squared
  // for aim near the centre
  auto curve = [](float v) { return v * std::fabs(v); };
  move->yaw_speed = -curve(g_in.look_x) * 220.0f;
  move->pitch_speed = curve(g_in.look_y) * 150.0f;
  move->mouse_x = g_in.mouse_x;
  move->mouse_y = g_in.mouse_y;
  g_in.mouse_x = g_in.mouse_y = 0;
}

} // extern "C"

EMU_SDK_CORE(s_info)
