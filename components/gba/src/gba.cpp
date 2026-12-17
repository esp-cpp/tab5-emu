// GBA core glue: a minimal libretro host for gpSP's front end. Built into
// the firmware, or as an emulator-SDK core (EMU_SDK_CORE_BUILD: ../sdk), where
// the ROM cache's arena is the core's scratch block and the recompiler's code
// memory is the SDK's (memory::alloc_code / sync_code).
#include "shared_memory.h"
#include "gba.hpp"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(EMU_SDK_CORE_BUILD)
#include "emu/sdk.hpp"
#else
#include <esp_cache.h>
#endif
#include <esp_heap_caps.h>
#include <esp_timer.h>

#include "box-emu.hpp"
#include "statistics.hpp"

#include <algorithm>
#include <sdkconfig.h>
#if CONFIG_JK_ESP_DEBUG
// the JK component's sampling profiler (tick hook on core 0); weak so this
// component does not depend on it
extern "C" void jk_prof_start(void) __attribute__((weak));
extern "C" void jk_prof_dump(int top) __attribute__((weak));
#endif

#include <libretro.h>

namespace {
bool g_initialized = false;
// rendered vs skipped frames (the frame-time statistics blend both)
uint64_t g_rendered_frames = 0, g_rendered_us = 0, g_skipped_frames = 0, g_skipped_us = 0;
bool g_frame_rendered = false;
uint64_t g_next_due = 0; // cumulative frame deadline (esp_timer us)
uint32_t g_audio_rate = 32768;
int g_frame_index = 0;
uint8_t *g_last_frame = nullptr;
retro_audio_buffer_status_callback_t g_audio_status_cb = nullptr;
uint64_t g_last_elapsed = 0;
float g_fps = 59.7275f;
int g_skip_run = 0; // consecutive skipped frames (bounded by the core's FRAMESKIP_MAX)

constexpr size_t GBA_W = 240, GBA_H = 160;

// core options the host answers
struct Option {
  const char *key;
  const char *value;
};
const Option OPTIONS[] = {
    {"gpsp_frameskip", "auto"},     // skip when the host reports an audio underrun
    {"gpsp_sound_rate", "32768"},   // native-ish bandwidth, half the mixing work
#if CONFIG_TAB5_EMU_GBA_DYNAREC
    {"gpsp_drc", "enabled"},        // the RISC-V recompiler (gpsp/riscv)
#else
    {"gpsp_drc", "disabled"},       // the interpreter
#endif
    {"gpsp_bios", "auto"},          // gba_bios.bin next to the ROM if present
    {"gpsp_boot_mode", "game"},
    {"gpsp_color_correction", "disabled"},
    {"gpsp_frame_mixing", "disabled"},
    {"gpsp_sprlim", "disabled"},
    {"gpsp_rtc", "auto"},
    {"gpsp_rumble", "disabled"},
    {"gpsp_serial", "auto"},
    {"gpsp_turbo_period", "4"},
    {"gpsp_frameskip_threshold", "33"},
    {"gpsp_frameskip_interval", "0"},
};

void log_cb(enum retro_log_level level, const char *fmt, ...) {
  if (level < RETRO_LOG_INFO) return;
  char buf[256];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  fmt::print("[gpsp] {}", buf);
}

bool environ_cb(unsigned cmd, void *data) {
  switch (cmd) {
  case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
    return *static_cast<enum retro_pixel_format *>(data) == RETRO_PIXEL_FORMAT_RGB565;
  case RETRO_ENVIRONMENT_GET_VARIABLE: {
    auto *var = static_cast<struct retro_variable *>(data);
    for (const auto &o : OPTIONS) {
      if (strcmp(o.key, var->key) == 0) {
        var->value = o.value;
        return true;
      }
    }
    var->value = nullptr;
    return false;
  }
  case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
    *static_cast<bool *>(data) = false;
    return true;
  case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
    static_cast<struct retro_log_callback *>(data)->log = &log_cb;
    return true;
  case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
    return true;
  case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK: {
    auto *cb = static_cast<const struct retro_audio_buffer_status_callback *>(data);
    g_audio_status_cb = cb ? cb->callback : nullptr;
    return true;
  }
  case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: {
    auto *av = static_cast<const struct retro_system_av_info *>(data);
    g_fps = av->timing.fps;
    BoxEmu::get().audio_sample_rate(static_cast<uint32_t>(av->timing.sample_rate));
    return true;
  }
  case RETRO_ENVIRONMENT_SET_MESSAGE:
    fmt::print("[gpsp] {}\n", static_cast<const struct retro_message *>(data)->msg);
    return true;
  case RETRO_ENVIRONMENT_SET_MESSAGE_EXT:
    fmt::print("[gpsp] {}\n", static_cast<const struct retro_message_ext *>(data)->msg);
    return true;
  case RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION:
    *static_cast<unsigned *>(data) = 1;
    return true;
  default:
    return false; // system dir, VFS, perf, rumble, memory maps, netpacket, ...
  }
}

void video_cb(const void *data, unsigned width, unsigned height, size_t pitch) {
  if (!data) return; // skipped frame
  g_frame_rendered = true;
  auto &emu = BoxEmu::get();
  uint8_t *dst = g_frame_index ? emu.frame_buffer1() : emu.frame_buffer0();
  if (!dst) return;
  const size_t row = width * 2;
  if (pitch == row) {
    memcpy(dst, data, row * height);
  } else {
    for (unsigned y = 0; y < height; y++) {
      memcpy(dst + y * row, static_cast<const uint8_t *>(data) + y * pitch, row);
    }
  }
  g_last_frame = dst;
  emu.push_frame(dst);
  g_frame_index ^= 1;
}

size_t audio_batch_cb(const int16_t *data, size_t frames) {
  if (!BoxEmu::get().is_muted()) {
    BoxEmu::get().play_audio(reinterpret_cast<const uint8_t *>(data), frames * 4);
  }
  return frames;
}

void input_poll_cb() {}

int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
  if (port != 0 || device != RETRO_DEVICE_JOYPAD) return 0;
  const auto st = BoxEmu::get().gamepad_state();
  // shoulders: the gamepad's / keyboard's L and R, or the touch pad's X / Y
  const bool l = st.l || st.x, r = st.r || st.y;
  int16_t mask = 0;
  if (st.b) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_B;
  if (st.a) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_A;
  if (st.select) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_SELECT;
  if (st.start) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_START;
  if (st.up) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_UP;
  if (st.down) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_DOWN;
  if (st.left) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_LEFT;
  if (st.right) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_RIGHT;
  if (l) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_L;
  if (r) mask |= 1 << RETRO_DEVICE_ID_JOYPAD_R;
  if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return mask;
  return (mask >> id) & 1;
}
} // namespace

extern "C" {
extern uint8_t *ewram, *iwram, *vram, *gamepak_backup;
extern int32_t *sound_buffer;
extern uint8_t (*obj_priority_list)[160][128];
size_t gpsp_sound_buffer_bytes(void);
size_t gpsp_obj_priority_bytes(void);
}
// The ROM cache's 1 MB blocks (gpSP init_gamepak_buffer): slices of the
// HAL's ROM arena first, then the heap. The arena stays reserved at its boot
// address for the carts that keep address-bound save states in it (MGS,
// TPM); releasing it for the cache let it come back somewhere else.
// The core asks for blocks until it has ROM_BUFFER_SIZE or one fails, so the
// heap ones stop short of the last PSRAM_RESERVE bytes: the frame buffers,
// the pause menu's screenshots and a save state's buffer come after it.
namespace {
uint32_t g_arena_slices = 0; // bit i: slice i of the ROM arena is a cache block
constexpr size_t PSRAM_RESERVE = 2 * 1024 * 1024;
#if defined(EMU_SDK_CORE_BUILD)
// the arena: the core's scratch block (gba_set_arena(), from the core's start)
uint8_t *g_arena = nullptr;
size_t g_arena_size = 0;
uint8_t *arena() { return g_arena; }
size_t arena_size() { return g_arena_size; }
#else
uint8_t *arena() { return Tab5Emu::get().rom_arena(Tab5Emu::rom_arena_size()); }
size_t arena_size() { return Tab5Emu::rom_arena_size(); }
#endif
}
#if defined(EMU_SDK_CORE_BUILD)
void gba_set_arena(uint8_t *arena, size_t bytes) {
  g_arena = arena;
  g_arena_size = bytes;
  g_arena_slices = 0;
}
#endif
extern "C" void *gpsp_rom_block_alloc(size_t bytes) {
  if (auto *arena_start = arena()) {
    const size_t n = std::min<size_t>(arena_size() / bytes, 32);
    for (size_t i = 0; i < n; i++) {
      if (!(g_arena_slices & (1u << i))) {
        g_arena_slices |= 1u << i;
        return arena_start + i * bytes;
      }
    }
  }
  if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < bytes + PSRAM_RESERVE) {
    return nullptr; // a smaller cache pages the rest of the ROM from the card
  }
  return malloc(bytes);
}
extern "C" void gpsp_rom_block_free(void *p) {
  const auto *arena_start = arena();
  const auto *b = static_cast<const uint8_t *>(p);
  if (arena_start && b >= arena_start && b < arena_start + arena_size()) {
    g_arena_slices &= ~(1u << ((b - arena_start) / (1024 * 1024)));
    return;
  }
  free(p);
}

#if CONFIG_TAB5_EMU_GBA_DYNAREC
// The recompiler's translation caches: PSRAM (executable: the PMP is off, see
// sdkconfig.defaults), allocated at retro_init, before the ROM cache takes
// what is left, and freed at retro_deinit.
extern "C" void *gpsp_jit_block_alloc(unsigned size) {
#if defined(EMU_SDK_CORE_BUILD)
  void *p = emu::sdk::memory::alloc_code(size, 64); // (SDK 1.6)
#else
  void *p = heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
  if (!p) fmt::print("gba: no PSRAM for the recompiler's {} KB cache: interpreter\n", size / 1024);
  return p;
}
#if defined(EMU_SDK_CORE_BUILD)
extern "C" void gpsp_jit_block_free(void *p) { emu::sdk::memory::free(p); }
#else
extern "C" void gpsp_jit_block_free(void *p) { heap_caps_free(p); }
#endif
// New code was written through the data cache: write it back and drop the
// range from the caches (the instruction caches included) before it runs,
// as the overlay loader does (components/tab5-emu/src/overlay.c)
extern "C" void gpsp_riscv_cache_sync(void *start, void *end) {
  const size_t n = static_cast<uint8_t *>(end) - static_cast<uint8_t *>(start);
#if defined(EMU_SDK_CORE_BUILD)
  emu::sdk::memory::sync_code(start, n);
#else
  if (n) {
    esp_cache_msync(start, n,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  }
  __asm__ volatile("fence.i" ::: "memory");
#endif
}
#endif

// the core's big RAM arrays, from the shared pool the emulators hand around
// (components/shared_memory); zeroed, as the statics they replace were
static bool gba_shared_alloc() {
  struct Item { void **p; size_t bytes; const char *name; };
  const Item items[] = {
      {reinterpret_cast<void **>(&ewram), 1024 * 256 * 2, "ewram"},
      {reinterpret_cast<void **>(&iwram), 1024 * 32 * 2, "iwram"},
      {reinterpret_cast<void **>(&vram), 1024 * 96, "vram"},
      {reinterpret_cast<void **>(&gamepak_backup), 1024 * 128, "gamepak_backup"},
      {reinterpret_cast<void **>(&sound_buffer), gpsp_sound_buffer_bytes(), "sound_buffer"},
      {reinterpret_cast<void **>(&obj_priority_list), gpsp_obj_priority_bytes(), "obj_priority_list"},
  };
  for (const auto &it : items) {
    shared_mem_request_t req{.size = it.bytes, .region = SHARED_MEM_CACHE_LINE, .storage = SHARED_MEM_PSRAM};
    *it.p = shared_mem_allocate(&req);
    if (!*it.p) {
      fmt::print("gba: no shared memory for {} ({} bytes)\n", it.name, it.bytes);
      return false;
    }
    memset(*it.p, 0, it.bytes);
  }
  return true;
}
static void gba_shared_free() {
  shared_mem_clear();
  ewram = iwram = vram = gamepak_backup = nullptr;
  sound_buffer = nullptr;
  obj_priority_list = nullptr;
}

void init_gba(const std::string &rom_path) {
  g_initialized = false;
  if (!gba_shared_alloc()) {
    gba_shared_free();
    return;
  }
  // the two frame buffers video_cb alternates between, before the ROM cache
  // takes what PSRAM is left (allocated on first use, they came after it, and
  // with the second one missing no frame reached the screen)
  auto &emu = BoxEmu::get();
  if (!emu.frame_buffer0() || !emu.frame_buffer1()) {
    fmt::print("gba: no memory for the frame buffers\n");
    gba_shared_free();
    return;
  }
  retro_set_environment(&environ_cb);
  retro_set_video_refresh(&video_cb);
  retro_set_audio_sample_batch(&audio_batch_cb);
  retro_set_input_poll(&input_poll_cb);
  retro_set_input_state(&input_state_cb);
  retro_init();
  struct retro_game_info info = {};
  info.path = rom_path.c_str();
  if (!retro_load_game(&info)) {
    fmt::print("gba: could not load '{}'\n", rom_path);
    retro_deinit();
    gba_shared_free();
    return;
  }
  struct retro_system_av_info av = {};
  retro_get_system_av_info(&av);
  g_fps = av.timing.fps;
  emu.palette(nullptr);
  g_audio_rate = static_cast<uint32_t>(av.timing.sample_rate);
  emu.audio_sample_rate(g_audio_rate);
#if !defined(EMU_SDK_CORE_BUILD)
  emu.audio_max_wait_ms(30);
#endif
  emu.native_size(GBA_W, GBA_H, GBA_W);
  g_frame_index = 0;
  g_last_elapsed = 0;
  g_skip_run = 0;
  reset_frame_time();
  g_rendered_frames = g_rendered_us = g_skipped_frames = g_skipped_us = 0;
  g_next_due = 0;
#if CONFIG_JK_ESP_DEBUG
  if (jk_prof_start) {
    jk_prof_start(); // PC histogram of core 0 (this task), dumped at deinit
  }
#endif
  g_initialized = true;
  fmt::print("gba: '{}' loaded, {:.2f} fps, audio {} Hz, state {} bytes\n", rom_path, g_fps,
             static_cast<unsigned>(av.timing.sample_rate), retro_serialize_size());
}

void reset_gba_core() {
  if (g_initialized) retro_reset();
}

void run_gba_rom() {
  if (!g_initialized) return;
  const auto start = esp_timer_get_time();
  const uint64_t frame_us = static_cast<uint64_t>(1e6 / g_fps);
  // cumulative pacing: frames are due at g_next_due, one frame apart; a
  // fast frame does not sleep the difference away when we are behind, it
  // pays back a slow one. Far behind (> 2 frames) -> resynchronize.
  if (g_next_due == 0 || start > g_next_due + 2 * frame_us) {
    g_next_due = start;
  }
  // the sleep below wakes up to a tick (1 ms) after the deadline, so a frame
  // that starts just past it is on time; only a quarter frame late is behind
  // (with no slack every frame after a sleep was "behind" and every other
  // frame was skipped, even at 4 ms a frame)
  const bool behind = start > g_next_due + frame_us / 4;
  // the core's "auto" frameskip skips a frame when the host reports an
  // audio underrun (up to 30 in a row). Rendering is a small part of a
  // frame here, so skipping barely catches up but makes the output choppy:
  // report an underrun only when behind AND the previous frame was
  // rendered, i.e. never skip two frames in a row.
  if (g_audio_status_cb) {
    const bool skip = behind && g_frame_rendered;
    g_audio_status_cb(true, skip ? 0 : 100, skip);
  }
  g_frame_rendered = false;
  retro_run();
  const auto end = esp_timer_get_time();
  const uint64_t elapsed = end - start;
  g_last_elapsed = elapsed;
  update_frame_time(elapsed);
  if (g_frame_rendered) {
    g_rendered_frames++;
    g_rendered_us += elapsed;
  } else {
    g_skipped_frames++;
    g_skipped_us += elapsed;
  }
  g_next_due += frame_us;
  // (no dynamic audio rate control: stretching the audio to the emulation
  // speed fills the DAC queue, the audio call then blocks the emulator and
  // the loop runs away; the occasional gap when a scene is slow is better)
  if (end < g_next_due) {
    std::this_thread::sleep_for(std::chrono::microseconds(g_next_due - end));
  } else {
    std::this_thread::yield();
  }
}

bool load_gba(std::string_view save_path) {
  if (!g_initialized || save_path.empty()) return false;
  // (stdio: in a core, std::ifstream would bring libstdc++'s streams along)
  FILE *f = fopen(std::string(save_path).c_str(), "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  const long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  std::vector<uint8_t> buf(size > 0 ? static_cast<size_t>(size) : 0);
  const bool read_all = size > 0 && fread(buf.data(), 1, buf.size(), f) == buf.size();
  fclose(f);
  if (!read_all) return false;
  if (!retro_unserialize(buf.data(), buf.size())) {
    fmt::print("gba: state load failed ({} bytes, expected {})\n", buf.size(), retro_serialize_size());
    return false;
  }
  return true;
}

bool save_gba(std::string_view save_path) {
  if (!g_initialized || save_path.empty()) return false;
  std::vector<uint8_t> buf(retro_serialize_size());
  if (!retro_serialize(buf.data(), buf.size())) return false;
  // (stdio: a short write or a failed flush at close is reported)
  FILE *f = fopen(std::string(save_path).c_str(), "wb");
  if (!f) return false;
  const bool ok = fwrite(buf.data(), 1, buf.size(), f) == buf.size();
  if (fclose(f) != 0 || !ok) {
    fmt::print("gba: state save to {} failed\n", save_path);
    return false;
  }
  return true;
}

bool gba_running() { return g_initialized; }

std::span<uint8_t> get_gba_video_buffer() {
  if (!g_initialized || !g_last_frame) return {};
  return {g_last_frame, GBA_W * GBA_H * 2};
}

void deinit_gba() {
  if (!g_initialized) return;
  g_initialized = false;
#if CONFIG_JK_ESP_DEBUG
  if (jk_prof_dump) {
    jk_prof_dump(200);
  }
#endif
  fmt::print("gba: {} rendered frames at {:.1f} ms, {} skipped frames at {:.1f} ms\n", g_rendered_frames,
             g_rendered_frames ? g_rendered_us / 1000.0 / g_rendered_frames : 0.0, g_skipped_frames,
             g_skipped_frames ? g_skipped_us / 1000.0 / g_skipped_frames : 0.0);
  retro_unload_game();
  retro_deinit();
  gba_shared_free();
  BoxEmu::get().audio_sample_rate(48000);
  g_last_frame = nullptr;
  g_audio_status_cb = nullptr;
}
