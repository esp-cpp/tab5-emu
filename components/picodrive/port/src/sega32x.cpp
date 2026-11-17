// Sega 32X (and Mega Drive) on PicoDrive: the board side of the port. The
// core's memory, the SH-2 recompiler's code cache and the frame loop.
#include "sega32x.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_timer.h>
#include <hal/cache_ll.h>

#include "box-emu.hpp"
#include "pd_port.h"
#include "statistics.hpp"

namespace {
constexpr int SOUND_RATE = 48000; // the DAC's rate: the HAL passes it straight through
constexpr size_t W = PD_MAX_WIDTH, H = PD_MAX_HEIGHT;
constexpr int MAX_SKIPS = 2; // frames in a row drawn to nowhere when behind

bool g_initialized = false;
int g_frame_index = 0;
uint8_t *g_last_frame = nullptr;
uint64_t g_next_due = 0;
int g_skip_run = 0;
int g_width = 0, g_height = 0;

// the rom (ROM arena when it fits, rounded up to 512 KB by the core) and,
// after it in the arena when there is room, the recompiler's code cache
uint8_t *g_rom_in_arena = nullptr;
size_t g_rom_bytes = 0;
void *g_tcache = nullptr;
bool g_tcache_in_arena = false;

uint32_t g_frames = 0;
// the perf lines of a run: kept in memory, written next to the saves when the
// game ends (the Tab5's console can't be watched while it runs)
std::string g_perf_log;

struct Perf {
  uint64_t start_us{0}, emu_us{0}, drawn_us{0};
  uint32_t frames{0}, drawn{0};
} g_perf;

void audio(const int16_t *stereo, int frames) {
  if (!BoxEmu::get().is_muted())
    BoxEmu::get().play_audio(reinterpret_cast<const uint8_t *>(stereo), frames * 4);
}

uint16_t pad_bits() {
  const auto st = BoxEmu::get().gamepad_state();
  uint16_t pad = 0;
  if (st.up) pad |= PD_UP;
  if (st.down) pad |= PD_DOWN;
  if (st.left) pad |= PD_LEFT;
  if (st.right) pad |= PD_RIGHT;
  // A B C left to right, as the Genesis core has them
  if (st.b) pad |= PD_A;
  if (st.a) pad |= PD_B;
  if (st.y) pad |= PD_C;
  if (st.start) pad |= PD_START;
  // the six-button pad's X Y Z and MODE
  if (st.l) pad |= PD_X;
  if (st.x) pad |= PD_Y;
  if (st.r) pad |= PD_Z;
  if (st.select) pad |= PD_MODE;
  return pad;
}

void perf_report(uint64_t now) {
  if (!g_perf.start_us) {
    g_perf = {.start_us = now};
    return;
  }
  if (now - g_perf.start_us < 5'000'000)
    return;
  const double secs = (now - g_perf.start_us) / 1e6;
  const auto line =
      fmt::format("[32x perf] fps={:.1f} drawn={:.1f}/s emu={:.1f}ms drawn_frame={:.1f}ms int_free={} psram_free={}\n",
                  g_perf.frames / secs, g_perf.drawn / secs, g_perf.emu_us / 1000.0 / std::max<uint32_t>(g_perf.frames, 1),
                  g_perf.drawn_us / 1000.0 / std::max<uint32_t>(g_perf.drawn, 1),
                  heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  fmt::print("{}", line);
  if (g_perf_log.size() < 16 * 1024)
    g_perf_log += line;
  g_perf = {.start_us = now};
}
} // namespace

/////////////////////////////////////////////////////////////////////////////
// Sampling profiler (idf.py -DPD_PROFILE=1 build): core 0's PC at each tick,
// recompiled SH-2 code as one bucket; /sdcard/saves/32x_prof.txt at the end
/////////////////////////////////////////////////////////////////////////////
#if PD_PROFILE
#include <esp_freertos_hooks.h>
#include <riscv/csr.h>
namespace {
constexpr int PROF_SLOTS = 4096;
struct ProfSlot {
  uint32_t pc, count;
};
ProfSlot *g_prof = nullptr;
volatile uint32_t g_prof_total = 0, g_prof_drc = 0, g_prof_other_task = 0, g_prof_dropped = 0;
volatile bool g_prof_on = false;
TaskHandle_t g_prof_task = nullptr;
uint32_t g_prof_tc0 = 0, g_prof_tc1 = 0;

void IRAM_ATTR prof_tick() {
  if (!g_prof_on)
    return;
  g_prof_total = g_prof_total + 1;
  if (xTaskGetCurrentTaskHandle() != g_prof_task) {
    g_prof_other_task = g_prof_other_task + 1;
    return;
  }
  const uint32_t pc = RV_READ_CSR(mepc);
  if (pc >= g_prof_tc0 && pc < g_prof_tc1) {
    g_prof_drc = g_prof_drc + 1;
    return;
  }
  const uint32_t h = (pc >> 1) * 2654435761u;
  for (int i = 0; i < 8; i++) {
    auto &s = g_prof[(h + i) & (PROF_SLOTS - 1)];
    if (s.pc == pc) {
      s.count++;
      return;
    }
    if (!s.pc) {
      s.pc = pc;
      s.count = 1;
      return;
    }
  }
  g_prof_dropped = g_prof_dropped + 1;
}

void prof_start() {
  static bool registered = false;
  if (!g_prof)
    g_prof = static_cast<ProfSlot *>(heap_caps_calloc(PROF_SLOTS, sizeof(ProfSlot), MALLOC_CAP_SPIRAM));
  if (!g_prof)
    return;
  memset(g_prof, 0, PROF_SLOTS * sizeof(ProfSlot));
  g_prof_total = g_prof_drc = g_prof_other_task = g_prof_dropped = 0;
  g_prof_task = xTaskGetCurrentTaskHandle();
  if (!registered) {
    esp_register_freertos_tick_hook_for_cpu(prof_tick, 0);
    registered = true;
  }
  g_prof_on = true;
}

void prof_dump() {
  g_prof_on = false;
  if (!g_prof)
    return;
  std::sort(g_prof, g_prof + PROF_SLOTS, [](const ProfSlot &a, const ProfSlot &b) { return a.count > b.count; });
  if (FILE *f = fopen("/sdcard/saves/32x_prof.txt", "w")) {
    fprintf(f, "total %lu drc %lu other_task %lu dropped %lu\n", (unsigned long)g_prof_total,
            (unsigned long)g_prof_drc, (unsigned long)g_prof_other_task, (unsigned long)g_prof_dropped);
    for (int i = 0; i < PROF_SLOTS && g_prof[i].count; i++)
      fprintf(f, "%08lx %lu\n", (unsigned long)g_prof[i].pc, (unsigned long)g_prof[i].count);
    fclose(f);
  }
  heap_caps_free(g_prof);
  g_prof = nullptr;
}
} // namespace
#endif

/////////////////////////////////////////////////////////////////////////////
// PicoDrive's platform hooks
/////////////////////////////////////////////////////////////////////////////

extern "C" {
void *plat_mmap(unsigned long addr, size_t size, int need_exec, int is_fixed) {
  auto &emu = Tab5Emu::get();
  if (addr == 0x02000000 && !g_rom_in_arena && size <= emu.rom_arena_size()) {
    // the cartridge: into the ROM arena reserved at boot
    if ((g_rom_in_arena = emu.rom_arena(size))) {
      g_rom_bytes = size;
      memset(g_rom_in_arena, 0, size);
      return g_rom_in_arena;
    }
  }
  return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void *plat_mremap(void *ptr, size_t oldsize, size_t newsize) {
  if (ptr && ptr == g_rom_in_arena) {
    if (newsize <= Tab5Emu::get().rom_arena_size() && !g_tcache_in_arena) {
      g_rom_bytes = newsize;
      return ptr;
    }
    void *p = heap_caps_malloc(newsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
      memcpy(p, ptr, std::min(oldsize, newsize));
      g_rom_in_arena = nullptr;
    }
    return p;
  }
  void *p = heap_caps_realloc(ptr, newsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p && newsize > oldsize)
    memset(static_cast<uint8_t *>(p) + oldsize, 0, newsize - oldsize);
  return p;
}

void plat_munmap(void *ptr, size_t size) {
  if (ptr && ptr == g_rom_in_arena) {
    g_rom_in_arena = nullptr;
    return;
  }
  heap_caps_free(ptr);
}

// the SH-2 recompiler's code: PSRAM is executable (no memory protection)
void *plat_mem_get_for_drc(size_t size) {
  if (g_tcache)
    return g_tcache;
  auto &emu = Tab5Emu::get();
  const size_t used = (g_rom_bytes + 4095) & ~size_t(4095);
  if (g_rom_in_arena && used + size <= emu.rom_arena_size()) {
    g_tcache = g_rom_in_arena + used;
    g_tcache_in_arena = true;
  } else {
    g_tcache = heap_caps_aligned_alloc(128, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  fmt::print("32x: {} KB code cache at {} ({})\n", size / 1024, g_tcache, g_tcache_in_arena ? "rom arena" : "heap");
#if PD_PROFILE
  g_prof_tc0 = reinterpret_cast<uint32_t>(g_tcache);
  g_prof_tc1 = g_prof_tc0 + size;
#endif
  return g_tcache;
}

int plat_mem_set_exec(void *ptr, size_t size) { return 0; }

// new code: from the (shared) L1 data cache to the unified L2, and out of
// both cores' L1 instruction caches
void cache_flush_d_inval_i(void *start, void *end) {
  const uint32_t a = reinterpret_cast<uint32_t>(start) & ~63u;
  const uint32_t size = ((reinterpret_cast<uint32_t>(end) + 63) & ~63u) - a;
  if (!size)
    return;
  cache_ll_l1_writeback_dcache_addr(CACHE_LL_ID_ALL, a, size);
  cache_ll_l1_invalidate_icache_addr(CACHE_LL_ID_ALL, a, size);
  asm volatile("fence.i" ::: "memory");
}
} // extern "C"

/////////////////////////////////////////////////////////////////////////////

bool init_32x(const std::string &rom_path) {
  g_initialized = false;
  auto &emu = BoxEmu::get();
  if (!emu.frame_buffer0() || !emu.frame_buffer1()) {
    fmt::print("32x: no memory for the frame buffers\n");
    return false;
  }
  fmt::print("32x: psram free {} (largest {}), internal free {}\n", heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  if (pd_init(SOUND_RATE, audio)) {
    fmt::print("32x: no memory for the core\n");
    return false;
  }
  if (pd_load(rom_path.c_str())) {
    pd_deinit();
    return false;
  }
  emu.palette(nullptr);
  emu.audio_sample_rate(SOUND_RATE);
  emu.audio_max_wait_ms(30);
  emu.native_size(W, 224, W);
  g_width = 320;
  g_height = 224;
  g_frame_index = 0;
  g_next_due = 0;
  g_skip_run = 0;
  g_perf = {};
  g_frames = 0;
  g_perf_log.clear();
  reset_frame_time();
  g_initialized = true;
#if PD_PROFILE
  prof_start();
#endif
  fmt::print("32x: '{}' loaded ({}), psram free {}, internal free {}\n", rom_path, pd_is_pal() ? "PAL" : "NTSC",
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  return true;
}

void reset_32x() {
  if (g_initialized)
    pd_reset();
}

void run_32x_rom() {
  if (!g_initialized)
    return;
  auto &emu = BoxEmu::get();
  const auto start = esp_timer_get_time();
  const uint64_t frame_us = pd_is_pal() ? 20000 : 16683;
  if (g_next_due == 0 || start > g_next_due + 4 * frame_us)
    g_next_due = start; // (a long stall, e.g. the menu: don't run to catch up)
  const bool behind = start > g_next_due + frame_us / 4;
  const bool draw = !behind || g_skip_run >= MAX_SKIPS;

  uint8_t *dst = g_frame_index ? emu.frame_buffer1() : emu.frame_buffer0();
  pd_run_frame(pad_bits(), draw ? reinterpret_cast<uint16_t *>(dst) : nullptr);
  g_frames++;
  if (draw) {
    int w, h;
    pd_video_size(&w, &h);
    if (w != g_width || h != g_height) {
      g_width = w;
      g_height = h;
      emu.native_size(w, h, W);
    }
    emu.push_frame(dst);
    g_last_frame = dst;
    g_frame_index ^= 1;
    g_skip_run = 0;
  } else {
    g_skip_run++;
  }

  const auto end = esp_timer_get_time();
  update_frame_time(end - start);
  g_perf.frames++;
  g_perf.emu_us += end - start;
  if (draw) {
    g_perf.drawn++;
    g_perf.drawn_us += end - start;
  }
  perf_report(end);

  g_next_due += frame_us;
  if (end < g_next_due)
    std::this_thread::sleep_for(std::chrono::microseconds(g_next_due - end));
  else
    std::this_thread::yield();
}

bool load_32x(std::string_view save_path) {
  if (!g_initialized || save_path.empty())
    return false;
  return pd_state(std::string(save_path).c_str(), 0) == 0;
}

bool save_32x(std::string_view save_path) {
  if (!g_initialized || save_path.empty())
    return false;
  return pd_state(std::string(save_path).c_str(), 1) == 0;
}

uint32_t frames_32x() { return g_frames; }

std::span<uint8_t> get_32x_video_buffer() {
  if (!g_initialized || !g_last_frame)
    return {};
  return {g_last_frame, static_cast<size_t>(W * g_height * 2)};
}

void deinit_32x() {
  if (!g_initialized)
    return;
  g_initialized = false;
#if PD_PROFILE
  prof_dump();
#endif
  if (FILE *f = fopen("/sdcard/saves/32x_perf.txt", "w")) {
    fputs(g_perf_log.c_str(), f);
    fclose(f);
  }
  g_perf_log.clear();
  pd_deinit();
  if (!g_tcache_in_arena)
    heap_caps_free(g_tcache);
  g_tcache = nullptr;
  g_tcache_in_arena = false;
  BoxEmu::get().audio_sample_rate(48000);
  g_last_frame = nullptr;
}
