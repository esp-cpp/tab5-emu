// SNES core glue for tab5-emu (snes9x2005 via snes_glue.c)
#include "snes.hpp"
#include "snes_glue.h"
#include "snes_r1.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#if defined(EMU_SDK_CORE_BUILD)
// (an emulator-SDK core, ../sdk: the ROM in the core's scratch block, the
// tasks and their signals the SDK's, the SuperFX's code in its code memory)
#include "emu/sdk.hpp"
#else
#include <esp_cache.h>
#endif
#include <esp_heap_caps.h>
#include <esp_timer.h>

#include "box-emu.hpp"
#include "statistics.hpp"

#include <sdkconfig.h>
#if CONFIG_JK_ESP_DEBUG
// the JK component's sampling profiler (tick hook on core 0); weak so this
// component does not depend on it
extern "C" void jk_prof_start(void) __attribute__((weak));
extern "C" void jk_prof_dump(int top) __attribute__((weak));
#endif

extern "C" {
#include "snes9x.h" // SNES_*_MASK
#include "apu_blargg.h" // S9xAPUAsyncWorker, APU_ASYNC_*
#include "fxjit.h"       // fx_jit_blocks / fx_jit_compiled, snes_host_fx_code_*
}

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace {
bool g_initialized = false;
// the last frame shown (and the one before): shown here or, with the drawing
// on both cores, by core 1; screenshots read them under g_shown_mutex
std::mutex g_shown_mutex;
uint8_t *g_last_frame = nullptr, *g_prev_frame = nullptr;
int g_last_w = 256, g_last_h = 224, g_last_pitch = 0;
int g_skip_run = 0;
constexpr int MAX_SKIP = 3;
// rendered vs skipped frames (the frame-time statistics blend both)
static uint64_t g_rendered_frames = 0, g_rendered_us = 0, g_skipped_frames = 0, g_skipped_us = 0;
static uint64_t g_next_due = 0; // cumulative frame deadline (esp_timer us)
// the last frame packed for a screenshot (the core's frames have a pitch)
std::vector<uint8_t> g_packed;
}

extern "C" uint32_t snes_host_read_joypad(int port) {
  if (port != 0) return 0;
  const auto st = BoxEmu::get().gamepad_state();
  uint32_t j = 0;
  if (st.a) j |= SNES_A_MASK;
  if (st.b) j |= SNES_B_MASK;
  if (st.x) j |= SNES_X_MASK;
  if (st.y) j |= SNES_Y_MASK;
  if (st.start) j |= SNES_START_MASK;
  if (st.select) j |= SNES_SELECT_MASK;
  if (st.up) j |= SNES_UP_MASK;
  if (st.down) j |= SNES_DOWN_MASK;
  if (st.left) j |= SNES_LEFT_MASK;
  if (st.right) j |= SNES_RIGHT_MASK;
  if (st.l) j |= SNES_TL_MASK; // gamepad L / keyboard Q
  if (st.r) j |= SNES_TR_MASK; // gamepad R / keyboard W
  return j;
}

static void *g_rom_heap_buffer = nullptr; // when the arena was not available
#if defined(EMU_SDK_CORE_BUILD)
static uint8_t *g_arena = nullptr; // the core's scratch block (snes_set_arena)
static size_t g_arena_size = 0;
void snes_set_arena(uint8_t *arena, size_t bytes) {
  g_arena = arena;
  g_arena_size = bytes;
}
static uint8_t *rom_arena(size_t size) { return size <= g_arena_size ? g_arena : nullptr; }
static size_t rom_arena_size() { return g_arena_size; }
#else
static uint8_t *rom_arena(size_t size) { return BoxEmu::get().rom_arena(size); }
static size_t rom_arena_size() { return BoxEmu::get().rom_arena_size(); }
#endif
extern "C" void *snes_host_rom_alloc(size_t size) {
  auto *p = rom_arena(size);
  if (!p) {
    fmt::print("snes: no ROM arena ({} bytes needed, {} reserved); trying the heap\n", size, rom_arena_size());
    g_rom_heap_buffer = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    p = static_cast<uint8_t *>(g_rom_heap_buffer);
  }
  return p;
}
extern "C" void snes_host_rom_free(void *p) {
  if (p && p == g_rom_heap_buffer) {
    heap_caps_free(g_rom_heap_buffer);
    g_rom_heap_buffer = nullptr;
  } // else: the arena is permanent
}

// The APU (SPC700 + DSP, about a third of a frame's work) on core 1, which
// otherwise only runs the video and audio-out tasks (S9xAPUAsyncStart in
// apu_blargg.c). Below both of those, so they preempt it.
//
// Its stack is in PSRAM, not the internal heap: that heap includes the LP
// SRAM (CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP), which the allocator
// uses once the HP SRAM has no block left that fits -- after Dark Forces or
// Jedi Knight it had none of 12 KB. A stack there made the SPC700 / DSP code
// about 8x slower (it spills to its stack constantly), the S-CPU then waited
// on it all frame, and every game ran at a few fps. In PSRAM (cached) it is
// as fast as in HP SRAM.
#if defined(EMU_SDK_CORE_BUILD)
// (the SDK's: a task that returns, join() frees; its wake-ups a binary
// semaphore, as the notifications collapse to one; priorities relative to
// the game's task, which the firmware build has at 20)
namespace {
emu::sdk::task::Task *g_apu_task = nullptr;
emu::sdk::sync::Semaphore *g_apu_wake = nullptr;
int32_t relative_priority(int32_t absolute) { return absolute - int32_t(uxTaskPriorityGet(nullptr)); }
void apu_task(void *) { S9xAPUAsyncWorker(); }
} // namespace
#else
namespace {
TaskHandle_t g_apu_task = nullptr;
SemaphoreHandle_t g_apu_done = nullptr;
void apu_task(void *) {
  S9xAPUAsyncWorker();
  xSemaphoreGive(g_apu_done);
  vTaskSuspend(nullptr); // parked: the joiner frees its TCB and stack
}
} // namespace
#endif
extern "C" int snes_host_apu_mode(void) {
#if CONFIG_TAB5_EMU_SNES_APU_CORE1
  return APU_ASYNC_THREAD;
#else
  return APU_ASYNC_OFF;
#endif
}
#if defined(EMU_SDK_CORE_BUILD)
extern "C" bool snes_host_apu_thread_start(void) {
  if (!g_apu_wake) g_apu_wake = emu::sdk::sync::semaphore(1, 0);
  if (!g_apu_wake) return false;
  g_apu_task = emu::sdk::task::start("snes_apu", apu_task, nullptr, 12 * 1024, relative_priority(19), 1,
                                     emu::sdk::memory::Kind::Psram);
  if (!g_apu_task) {
    fmt::print("snes: no APU task: the APU runs inline\n");
    return false;
  }
  return true;
}
extern "C" void snes_host_apu_block(void) { emu::sdk::sync::take(g_apu_wake, 5000); }
extern "C" void snes_host_apu_wake(void) {
  if (g_apu_task) emu::sdk::sync::give(g_apu_wake);
}
extern "C" void snes_host_apu_thread_join(void) {
  emu::sdk::task::join(g_apu_task);
  g_apu_task = nullptr;
  emu::sdk::sync::destroy(g_apu_wake);
  g_apu_wake = nullptr;
}
#else
extern "C" bool snes_host_apu_thread_start(void) {
  if (!g_apu_done) g_apu_done = xSemaphoreCreateBinary();
  if (!g_apu_done) return false;
  if (xTaskCreatePinnedToCoreWithCaps(apu_task, "snes_apu", 12 * 1024, nullptr, 19, &g_apu_task, 1,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    fmt::print("snes: no APU task: the APU runs inline\n");
    g_apu_task = nullptr;
    return false;
  }
  return true;
}
extern "C" void snes_host_apu_block(void) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5)); }
extern "C" void snes_host_apu_wake(void) {
  if (g_apu_task) xTaskNotifyGive(g_apu_task);
}
extern "C" void snes_host_apu_thread_join(void) {
  xSemaphoreTake(g_apu_done, portMAX_DELAY);
  // a task with a caps-allocated stack cannot delete itself: wait for it to
  // park, then free it from here
  while (eTaskGetState(g_apu_task) != eSuspended) {
    vTaskDelay(1);
  }
  vTaskDeleteWithCaps(g_apu_task);
  g_apu_task = nullptr;
}
#endif

// The drawing on both cores (snes_r1.h): the S-CPU records what the PPU
// draws the first lines of each frame from, and a second instance of the
// renderer draws them here meanwhile, showing the frames it completes.
// Below the APU (the S-CPU waits for it) and the video task; its stack in
// PSRAM, as the APU's (see above).
#if defined(EMU_SDK_CORE_BUILD)
namespace {
emu::sdk::task::Task *g_r1_task = nullptr;
emu::sdk::sync::Semaphore *g_r1_work = nullptr; // records queued (the drawing waits on it)
// whoever draws holds it: a mutex, so the S-CPU waiting for it lifts the
// drawing task over the APU until it lets go (priority inheritance)
emu::sdk::sync::Mutex *g_r1_lock = nullptr;
void r1_task(void *) { snes_r1_worker_run(); }
} // namespace
extern "C" int snes_host_r1_mode(void) { return 2; }
extern "C" bool snes_host_r1_thread_start(void) {
  if (!g_r1_work) g_r1_work = emu::sdk::sync::semaphore(1, 0);
  if (!g_r1_lock) g_r1_lock = emu::sdk::sync::mutex();
  if (!g_r1_work || !g_r1_lock) return false;
  g_r1_task = emu::sdk::task::start("snes_r1", r1_task, nullptr, 16 * 1024, relative_priority(5), 1,
                                    emu::sdk::memory::Kind::Psram);
  if (!g_r1_task) {
    fmt::print("snes: no drawing task: the S-CPU's thread draws the whole frame\n");
    return false;
  }
  return true;
}
extern "C" void snes_host_r1_wake(void) { emu::sdk::sync::give(g_r1_work); }
extern "C" void snes_host_r1_wait(void) { emu::sdk::sync::take(g_r1_work, 1000); }
extern "C" void snes_host_r1_lock(void) { emu::sdk::sync::lock(g_r1_lock, emu::sdk::sync::kForever); }
extern "C" void snes_host_r1_unlock(void) { emu::sdk::sync::unlock(g_r1_lock); }
extern "C" void snes_host_r1_thread_join(void) {
  emu::sdk::task::join(g_r1_task);
  g_r1_task = nullptr;
  emu::sdk::sync::destroy(g_r1_work);
  g_r1_work = nullptr;
  emu::sdk::sync::destroy(g_r1_lock);
  g_r1_lock = nullptr;
}
#else
namespace {
TaskHandle_t g_r1_task = nullptr;
SemaphoreHandle_t g_r1_done = nullptr;
SemaphoreHandle_t g_r1_work = nullptr; // records queued (the drawing waits on it)
// whoever draws holds it: a mutex, so the S-CPU waiting for it lifts the
// drawing task over the APU until it lets go (priority inheritance)
SemaphoreHandle_t g_r1_lock = nullptr;
void r1_task(void *) {
  snes_r1_worker_run();
  xSemaphoreGive(g_r1_done);
  vTaskSuspend(nullptr); // parked: the joiner frees its TCB and stack
}
} // namespace
extern "C" int snes_host_r1_mode(void) {
#if CONFIG_TAB5_EMU_SNES_RENDER_CORE1
  return 2;
#else
  return 0;
#endif
}
extern "C" bool snes_host_r1_thread_start(void) {
  if (!g_r1_done) g_r1_done = xSemaphoreCreateBinary();
  if (!g_r1_work) g_r1_work = xSemaphoreCreateBinary();
  if (!g_r1_lock) g_r1_lock = xSemaphoreCreateMutex();
  if (!g_r1_done || !g_r1_work || !g_r1_lock) return false;
  if (xTaskCreatePinnedToCoreWithCaps(r1_task, "snes_r1", 16 * 1024, nullptr, 5, &g_r1_task, 1,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    fmt::print("snes: no drawing task: the S-CPU's thread draws the whole frame\n");
    g_r1_task = nullptr;
    return false;
  }
  return true;
}
extern "C" void snes_host_r1_wake(void) { xSemaphoreGive(g_r1_work); }
extern "C" void snes_host_r1_wait(void) { xSemaphoreTake(g_r1_work, 1); }
extern "C" void snes_host_r1_lock(void) { xSemaphoreTake(g_r1_lock, portMAX_DELAY); }
extern "C" void snes_host_r1_unlock(void) { xSemaphoreGive(g_r1_lock); }
extern "C" void snes_host_r1_thread_join(void) {
  xSemaphoreTake(g_r1_done, portMAX_DELAY);
  while (eTaskGetState(g_r1_task) != eSuspended) {
    vTaskDelay(1);
  }
  vTaskDeleteWithCaps(g_r1_task);
  g_r1_task = nullptr;
}
#endif
extern "C" uint64_t snes_host_r1_time_us(void) { return esp_timer_get_time(); }
extern "C" void *snes_host_r1_alloc(size_t bytes) { return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
// the strip's depth buffers: HP SRAM, as the S-CPU's (see snes_glue.c)
extern "C" void *snes_host_r1_alloc_fast(size_t bytes) {
  return heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
}
extern "C" void snes_host_r1_free(void *p) { heap_caps_free(p); }
// a frame buffer about to be drawn into again (or freed): the video task
// may still have it, when it was shown last or just before (core 1 shows
// frames late, and a skipped frame does not swap the shown one)
static void wait_until_shown(const uint8_t *screen) {
  auto &emu = BoxEmu::get();
  // (woken as the video task finishes a frame: sleeping whole ticks cost
  // Yoshi's Island ~0.5 ms a frame; at most a tick when another waiter took
  // the wake-up)
  for (int i = 0; i < 100 && emu.frame_in_use(screen); i++) {
    emu.wait_frame(1);
  }
}
// a frame core 1 completed (on core 1, or here when the S-CPU's thread
// finished it); it stays valid until the next one is shown
static void show_frame(uint8_t *screen, int width, int height, int pitch) {
  auto &emu = BoxEmu::get();
  if (width != g_last_w || height != g_last_h) {
    // the frames pushed so far are converted at the old size first (polled:
    // the other core can take the video task's wake-up in wait_until_shown)
    const uint8_t *last;
    {
      std::lock_guard<std::mutex> lk(g_shown_mutex);
      last = g_last_frame;
    }
    wait_until_shown(last);
    emu.native_size(width, height, pitch / 2);
  }
  {
    std::lock_guard<std::mutex> lk(g_shown_mutex);
    g_prev_frame = g_last_frame;
    g_last_frame = screen;
    g_last_w = width;
    g_last_h = height;
    g_last_pitch = pitch;
  }
  emu.push_frame(screen);
}
extern "C" void snes_host_r1_present(const uint8_t *screen, int width, int height, int pitch) {
  show_frame(const_cast<uint8_t *>(screen), width, height, pitch);
}

// The SuperFX's blocks as RV32 code (snes9x2005/source/fxjit.c): PSRAM, which
// is executable (the PMP is off, as for the GBA's recompiler); new code is
// written back from the data cache and dropped from the instruction caches
// before it runs (as components/tab5-emu/src/overlay.c does)
extern "C" void *snes_host_fx_code_alloc(size_t bytes) {
#if defined(EMU_SDK_CORE_BUILD)
  void *p = emu::sdk::memory::alloc_code(bytes, 64); // (SDK 1.6)
#else
  void *p = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
  if (!p) fmt::print("snes: no PSRAM for the SuperFX's {} KB of code: its blocks run as calls\n", bytes / 1024);
  return p;
}
#if defined(EMU_SDK_CORE_BUILD)
extern "C" void snes_host_fx_code_free(void *p) { emu::sdk::memory::free(p); }
extern "C" void snes_host_fx_code_sync(void *p, size_t bytes) { emu::sdk::memory::sync_code(p, bytes); }
#else
extern "C" void snes_host_fx_code_free(void *p) { heap_caps_free(p); }
extern "C" void snes_host_fx_code_sync(void *p, size_t bytes) {
  if (bytes) {
    esp_cache_msync(p, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  }
  __asm__ volatile("fence.i" ::: "memory");
}
#endif

extern "C" void snes_host_audio(const int16_t *stereo, size_t frames) {
  if (BoxEmu::get().is_muted()) return;
  BoxEmu::get().play_audio(reinterpret_cast<const uint8_t *>(stereo), frames * 2 * sizeof(int16_t));
}

static void init_snes_common(bool ok);
void init_snes(uint8_t *romdata, size_t rom_data_size) { init_snes_common(snes_glue_init(romdata, rom_data_size)); }
void init_snes(const std::string &rom_path) { init_snes_common(snes_glue_init_file(rom_path.c_str())); }

static void init_snes_common(bool ok) {
  g_initialized = false;
  if (!ok) {
    fmt::print("snes: init failed (psram free {} largest {}, internal free {} largest {})\n",
               heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
               heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    snes_glue_deinit();
    return;
  }
  auto &emu = BoxEmu::get();
  emu.palette(nullptr);
  emu.audio_sample_rate(snes_glue_audio_rate());
#if !defined(EMU_SDK_CORE_BUILD)
  emu.audio_max_wait_ms(30);
#endif
  emu.native_size(256, 224, snes_glue_pitch() / 2);
  {
    std::lock_guard<std::mutex> lk(g_shown_mutex);
    g_last_w = 256;
    g_last_h = 224;
    g_last_pitch = 0;
    g_last_frame = g_prev_frame = nullptr;
  }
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
  fmt::print("snes: ROM loaded ({}), {} state bytes\n", snes_glue_pal() ? "PAL" : "NTSC", snes_glue_state_size());
}

void reset_snes() {
  if (g_initialized) snes_glue_reset();
}

void run_snes_rom() {
  if (!g_initialized) return;
  const auto start = esp_timer_get_time();
  const uint64_t frame_us = snes_glue_pal() ? 20000 : 16667;
  // cumulative pacing (fast frames pay back slow ones), resync when > 2
  // frames behind. A frame is skipped once the emulation is more than half
  // a frame late, never two in a row (skipping mostly makes the output
  // choppy): frames somewhat slower than the display's go drawn, drawn,
  // skipped rather than drawn, skipped.
  if (g_next_due == 0 || start > g_next_due + 2 * frame_us) {
    g_next_due = start;
  }
  const bool late = start > g_next_due + frame_us / 2;
  bool render = true;
  if (late && g_skip_run < 1) {
    render = false;
    g_skip_run++;
  } else {
    g_skip_run = 0;
  }
  uint8_t *screen = snes_glue_screen_swap();
  if (render) wait_until_shown(screen);
  // (false: drawn on both cores, core 1 shows it once its lines are drawn)
  const bool complete = snes_glue_run_frame(render);
  if (render && complete) show_frame(screen, snes_glue_width(), snes_glue_height(), snes_glue_pitch());
  const auto end = esp_timer_get_time();
  const uint64_t elapsed = end - start;
  update_frame_time(elapsed);
  if (render) {
    g_rendered_frames++;
    g_rendered_us += elapsed;
  } else {
    g_skipped_frames++;
    g_skipped_us += elapsed;
  }
  g_next_due += frame_us;
  if (end < g_next_due) {
    std::this_thread::sleep_for(std::chrono::microseconds(g_next_due - end));
  } else {
    std::this_thread::yield();
  }
}

bool load_snes(std::string_view save_path) {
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
  if (!snes_glue_state_load(buf.data(), buf.size())) {
    fmt::print("snes: state load failed ({} bytes, expected {})\n", buf.size(), snes_glue_state_size());
    return false;
  }
  return true;
}

bool save_snes(std::string_view save_path) {
  if (!g_initialized || save_path.empty()) return false;
  std::vector<uint8_t> buf(snes_glue_state_size());
  if (!snes_glue_state_save(buf.data(), buf.size())) return false;
  // (stdio: a short write or a failed flush at close is reported)
  FILE *f = fopen(std::string(save_path).c_str(), "wb");
  if (!f) return false;
  const bool ok = fwrite(buf.data(), 1, buf.size(), f) == buf.size();
  if (fclose(f) != 0 || !ok) {
    fmt::print("snes: state save to {} failed\n", save_path);
    return false;
  }
  return true;
}

bool snes_running() { return g_initialized; }

std::pair<size_t, size_t> get_snes_video_size() {
  std::lock_guard<std::mutex> lk(g_shown_mutex);
  return {static_cast<size_t>(g_last_w), static_cast<size_t>(g_last_h)};
}

std::span<uint8_t> get_snes_video_buffer() {
  if (!g_initialized) return {};
  // (one frame and its size: core 1 may show the next meanwhile)
  std::lock_guard<std::mutex> lk(g_shown_mutex);
  if (!g_last_frame) return {};
  const size_t w = g_last_w, h = g_last_h, pitch = g_last_pitch ? g_last_pitch : snes_glue_pitch();
  // the screenshot writer expects a packed frame; repack the pitch (into a
  // buffer deinit_snes() frees: a static one stayed in the middle of the
  // PSRAM heap after the game, splitting its largest block)
  auto &packed = g_packed;
  packed.resize(w * h * 2);
  for (size_t y = 0; y < h; y++) {
    memcpy(packed.data() + y * w * 2, g_last_frame + y * pitch, w * 2);
  }
  return packed;
}

void deinit_snes() {
  if (!g_initialized) return;
#if CONFIG_JK_ESP_DEBUG
  if (jk_prof_dump) {
    jk_prof_dump(200);
  }
#endif
  if (fx_jit_blocks) {
    fmt::print("snes: SuperFX: {} blocks decoded, {} compiled\n", fx_jit_blocks, fx_jit_compiled);
  }
  fmt::print("snes: {} rendered frames at {:.1f} ms, {} skipped frames at {:.1f} ms\n", g_rendered_frames,
             g_rendered_frames ? g_rendered_us / 1000.0 / g_rendered_frames : 0.0, g_skipped_frames,
             g_skipped_frames ? g_skipped_us / 1000.0 / g_skipped_frames : 0.0);
  if (snes_r1_on) {
    SnesR1Stats st;
    snes_r1_stats(&st);
    const double f = st.frames ? st.frames : 1;
    fmt::print("snes: {} frames split, at line {:.0f} on average: core 1 drew their first lines in {:.1f} ms ({:.1f} of "
               "them drawn on core 0, which completed {} frames core 1 was too far behind on, {:.2f} ms each; {:.1f} taking "
               "VRAM in), core 1 showed {} frames; {} flushes, {} VRAM copies, {:.0f} KB of records each\n",
               st.frames, st.split_lines / f, st.draw_us / 1000.0 / f, st.help_us / 1000.0 / f, st.helped_frames,
               st.helped_frames ? st.finish_us / 1000.0 / st.helped_frames : 0.0, st.vram_us / 1000.0 / f,
               st.deferred_frames, st.flushes, st.vram_copies, st.bytes / 1024.0 / f);
  }
  // what core 1 has still to draw is drawn and shown, and the video task done
  // with the frames, before their buffers go
  snes_r1_drain();
  wait_until_shown(g_last_frame);
  wait_until_shown(g_prev_frame);
  g_initialized = false;
  snes_glue_deinit();
  BoxEmu::get().audio_sample_rate(48000);
  {
    std::lock_guard<std::mutex> lk(g_shown_mutex);
    g_last_frame = g_prev_frame = nullptr;
  }
  std::vector<uint8_t>().swap(g_packed); // the screenshot buffer goes back too
}
