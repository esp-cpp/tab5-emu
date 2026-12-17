// Sega 32X (and Mega Drive) on PicoDrive: the board side of the port. The
// core's memory, the SH-2 recompiler's code cache and the frame loop.
#include "sega32x.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_cpu.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>
#if defined(EMU_SDK_CORE_BUILD)
// An emulator-SDK core (../sdk): the SH-2 and MD tasks are the SDK's, their
// wake-ups binary semaphores (task notifications collapse to one the same
// way); the ROM in the core's scratch block; the recompiler's code in the
// SDK's code memory
#include "emu/sdk.hpp"
#ifndef ESP_TASK_MAIN_PRIO
#define ESP_TASK_MAIN_PRIO 1 // (ESP-IDF's: the bottom priority but the idle task's)
#endif
#else
#include <freertos/idf_additions.h>
#include <esp_task.h>
#include <hal/cache_ll.h>
#include <soc/cache_reg.h>
#include <soc/soc.h>
#endif

#include "box-emu.hpp"
#include "pd_port.h"
#include "statistics.hpp"

namespace {
constexpr int SOUND_RATE = 22050; // (resampled to the DAC's 48 kHz: less sound to make, ~5% faster)
constexpr size_t W = PD_MAX_WIDTH, H = PD_MAX_HEIGHT;
constexpr int MAX_SKIPS = 1; // frames in a row drawn to nowhere when behind: draw at least every other one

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
  uint64_t sound_frames{0}; // (sound played: 100% of real time keeps the DAC fed)
} g_perf;

// Time stretch (WSOLA). When the emulation runs slower than the console, a
// frame's sound takes longer than its own length to make and the DAC drains
// the queue between frames: the sound comes out in bursts with gaps. Instead
// each frame's sound is stretched over the real time the frame took: grains
// of the input, each started where it best continues the one before (so the
// waveforms line up and the pitch stays), crossfaded together.
class Stretch {
public:
  static constexpr int HOP = 256;  // output frames per grain = crossfade length
  static constexpr int SEEK = 128; // how far a grain may move to line up
  static constexpr int CAP = 4096; // input frames held

  bool init() {
    if (!buf_)
      buf_ = static_cast<int16_t *>(heap_caps_malloc(CAP * 4, MALLOC_CAP_SPIRAM));
    for (int i = 0; i < HOP; i++)
      fade_[i] = static_cast<int16_t>(32767 * (0.5f - 0.5f * cosf(3.14159265f * (i + 0.5f) / HOP)));
    reset();
    return buf_ != nullptr;
  }
  void release() {
    heap_caps_free(buf_);
    buf_ = nullptr;
  }
  void reset() {
    len_ = 0;
    pos_ = SEEK;
    prev_ = SEEK - HOP;
  }
  // takes frames of stereo input, writes (about) frames * factor to out;
  // returns the frames written
  int process(const int16_t *in, int frames, float factor, int16_t *out, int out_cap) {
    frames = std::min(frames, CAP - len_);
    memcpy(buf_ + 2 * len_, in, frames * 4);
    len_ += frames;
    int n = 0;
    while (static_cast<int>(pos_) + SEEK + HOP <= len_ && prev_ + 2 * HOP <= len_ && n + HOP <= out_cap) {
      const int natural = prev_ + HOP;
      const int best = seek(natural, static_cast<int>(pos_));
      const int16_t *a = buf_ + 2 * natural, *b = buf_ + 2 * best;
      for (int i = 0; i < 2 * HOP; i++) {
        const int32_t w = fade_[i >> 1];
        out[2 * n + i] = static_cast<int16_t>((a[i] * (32767 - w) + b[i] * w) >> 15);
      }
      n += HOP;
      prev_ = best;
      pos_ += HOP / factor;
    }
    // drop what no grain can reach any more
    const int keep_from = std::min(prev_ + HOP, static_cast<int>(pos_) - SEEK);
    if (keep_from > 0) {
      memmove(buf_, buf_ + 2 * keep_from, (len_ - keep_from) * 4);
      len_ -= keep_from;
      prev_ -= keep_from;
      pos_ -= keep_from;
    }
    return n;
  }

private:
  // the start near target whose first HOP frames look most like those at
  // natural (normalised cross-correlation of the mono mix): coarse, then fine
  int seek(int natural, int target) const {
    const int lo = std::max(0, target - SEEK), hi = std::min(target + SEEK, len_ - HOP);
    if (natural >= lo && natural <= hi)
      return natural; // (the continuation itself is in range: a perfect match)
    auto score = [&](int c, int step) {
      float xy = 0, yy = 1;
      for (int i = 0; i < HOP; i += step) {
        const float x = buf_[2 * (natural + i)] + buf_[2 * (natural + i) + 1];
        const float y = buf_[2 * (c + i)] + buf_[2 * (c + i) + 1];
        xy += x * y;
        yy += y * y;
      }
      return xy * fabsf(xy) / yy; // (sign kept, no sqrt)
    };
    int best = std::clamp(target, lo, hi);
    float best_s = -3.4e38f;
    for (int c = lo; c <= hi; c += 4) {
      const float s = score(c, 4);
      if (s > best_s) {
        best_s = s;
        best = c;
      }
    }
    const int c0 = best;
    best_s = -3.4e38f;
    for (int c = std::max(lo, c0 - 3); c <= std::min(hi, c0 + 3); c++) {
      const float s = score(c, 2);
      if (s > best_s) {
        best_s = s;
        best = c;
      }
    }
    return best;
  }

  int16_t *buf_{nullptr};
  int16_t fade_[HOP];
  int len_{0};
  double pos_{0}; // where the next grain would start at the nominal rate
  int prev_{0};   // where the last grain started
} g_stretch;

int16_t *g_stretch_out = nullptr;
constexpr int STRETCH_OUT_FRAMES = 4096;
float g_stretch_factor = 1.0f;   // smoothed real time per frame / frame length
int64_t g_audio_last_us = 0;     // when the last frame's sound arrived
int64_t g_audio_play_us = 0;     // how long play_audio() held it up
std::atomic<bool> g_stretch_reset{false};

void audio(const int16_t *stereo, int frames) {
  auto &emu = BoxEmu::get();
  const int64_t now = esp_timer_get_time();
  if (g_stretch_reset.exchange(false) || g_audio_last_us == 0) {
    g_stretch.reset();
    g_stretch_factor = 1.0f;
  } else {
    // the time play_audio() spent waiting for room is the stretch overshooting:
    // left out, or waiting would stretch more, and so wait more
    const float frame_us = pd_is_pal() ? 20000.f : 16683.f;
    const float ratio = (now - g_audio_last_us - g_audio_play_us) / frame_us;
    if (ratio > 0.5f && ratio < 4.f) // (not a stall: the menu, a load)
      g_stretch_factor += (ratio - g_stretch_factor) * 0.125f;
  }
  g_audio_last_us = now;
  g_audio_play_us = 0;
  if (emu.is_muted())
    return;
  const int16_t *out = stereo;
  int n = frames;
  if (g_stretch_out) {
    // (a little over: the queue then fills and play_audio() paces instead of
    // the DAC running dry)
    const float factor = std::clamp(g_stretch_factor * 1.03f, 1.0f, 2.5f);
    n = g_stretch.process(stereo, frames, factor, g_stretch_out, STRETCH_OUT_FRAMES);
    out = g_stretch_out;
  }
  emu.play_audio(reinterpret_cast<const uint8_t *>(out), n * 4);
  g_perf.sound_frames += n;
  g_audio_play_us = esp_timer_get_time() - now;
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

#if PD_PROFILE
} // namespace
extern "C" unsigned int pd_stat_sh2_cycles[3];
extern "C" unsigned int pd_stat_par[16];
extern "C" unsigned int pd_stat_acc[2][0x100];
std::atomic<uint32_t> g_sh2_idle_cycles{0}, g_sh2_sleep_cycles{0}, g_md_frame_cycles{0};
// the SH-2 thread's instructions per cycle while it works
std::atomic<uint32_t> g_sh2_work_cycles{0}, g_sh2_work_insns{0};
// the hand-offs between the threads: the SH-2 thread's sleeps and how long a
// kick took to get it running again; main -> md task (a frame asked for) and
// md -> main (the frame done), in microseconds
std::atomic<int64_t> g_kick_us{0};
std::atomic<uint32_t> g_sh2_sleeps{0}, g_sh2_timeouts{0}, g_sh2_wakes{0}, g_sh2_wake_us{0}, g_sh2_wake_max{0};
int64_t g_req_us = 0, g_done_us = 0;
uint32_t g_md_wake_us = 0, g_md_wake_max = 0, g_main_wake_us = 0, g_main_wake_max = 0;
extern "C" unsigned int pd_stat_clock(void) { return esp_cpu_get_cycle_count(); }
namespace {
#endif

#if PD_PROFILE
// the caches' access counters: L1 per core's instruction side (ICache0/1) and
// data bus (dbus0/1 into the shared DCache), L2 the same buses one level down
struct CacheCnt {
  const char *name;
  uint32_t hit, miss;
};
constexpr CacheCnt CACHE_CNT[] = {
    {"L1 I core0", CACHE_L1_IBUS0_ACS_HIT_CNT_REG, CACHE_L1_IBUS0_ACS_MISS_CNT_REG},
    {"L1 I core1", CACHE_L1_IBUS1_ACS_HIT_CNT_REG, CACHE_L1_IBUS1_ACS_MISS_CNT_REG},
    {"L1 D core0", CACHE_L1_DBUS0_ACS_HIT_CNT_REG, CACHE_L1_DBUS0_ACS_MISS_CNT_REG},
    {"L1 D core1", CACHE_L1_DBUS1_ACS_HIT_CNT_REG, CACHE_L1_DBUS1_ACS_MISS_CNT_REG},
    {"L2 I core0", CACHE_L2_IBUS0_ACS_HIT_CNT_REG, CACHE_L2_IBUS0_ACS_MISS_CNT_REG},
    {"L2 I core1", CACHE_L2_IBUS1_ACS_HIT_CNT_REG, CACHE_L2_IBUS1_ACS_MISS_CNT_REG},
    {"L2 D core0", CACHE_L2_DBUS0_ACS_HIT_CNT_REG, CACHE_L2_DBUS0_ACS_MISS_CNT_REG},
    {"L2 D core1", CACHE_L2_DBUS1_ACS_HIT_CNT_REG, CACHE_L2_DBUS1_ACS_MISS_CNT_REG},
};
constexpr uint32_t CACHE_L1_CNT_BITS =
    CACHE_L1_IBUS0_CNT_ENA | CACHE_L1_IBUS1_CNT_ENA | CACHE_L1_DBUS0_CNT_ENA | CACHE_L1_DBUS1_CNT_ENA;
constexpr uint32_t CACHE_L2_CNT_BITS =
    CACHE_L2_IBUS0_CNT_ENA | CACHE_L2_IBUS1_CNT_ENA | CACHE_L2_DBUS0_CNT_ENA | CACHE_L2_DBUS1_CNT_ENA;
void cache_counters_restart() {
  // (the clear bits sit 16 above the enable bits)
  REG_WRITE(CACHE_L1_CACHE_ACS_CNT_CTRL_REG, CACHE_L1_CNT_BITS | (CACHE_L1_CNT_BITS << 16));
  REG_WRITE(CACHE_L2_CACHE_ACS_CNT_CTRL_REG, CACHE_L2_CNT_BITS | (CACHE_L2_CNT_BITS << 16));
  REG_WRITE(CACHE_L1_CACHE_ACS_CNT_CTRL_REG, CACHE_L1_CNT_BITS);
  REG_WRITE(CACHE_L2_CACHE_ACS_CNT_CTRL_REG, CACHE_L2_CNT_BITS);
}
std::string cache_counters_line(uint32_t frames) {
  std::string s = "[32x perf]   caches per frame (hits/misses):";
  for (const auto &c : CACHE_CNT) {
    const uint32_t h = REG_READ(c.hit), m = REG_READ(c.miss);
    s += fmt::format(" {} {}k/{}k ({:.1f}%)", c.name, h / 1000 / frames, m / 1000 / frames,
                     h + m ? 100.0 * m / (h + m) : 0.0);
  }
  cache_counters_restart();
  return s + "\n";
}
#endif

void perf_report(uint64_t now) {
  if (!g_perf.start_us) {
    g_perf = {.start_us = now};
#if PD_PROFILE
    cache_counters_restart();
#endif
    return;
  }
  if (now - g_perf.start_us < 5'000'000)
    return;
  const double secs = (now - g_perf.start_us) / 1e6;
  auto line =
      fmt::format("[32x perf] fps={:.1f} drawn={:.1f}/s emu={:.1f}ms drawn_frame={:.1f}ms sound={:.0f}% (x{:.2f}) "
                  "int_free={} psram_free={}\n",
                  g_perf.frames / secs, g_perf.drawn / secs, g_perf.emu_us / 1000.0 / std::max<uint32_t>(g_perf.frames, 1),
                  g_perf.drawn_us / 1000.0 / std::max<uint32_t>(g_perf.drawn, 1),
                  100.0 * g_perf.sound_frames / secs / SOUND_RATE, g_stretch_factor,
                  heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#if PD_PROFILE
  // where core 0's time went per frame: each SH-2, the whole SH-2 sync, rest
  const double us_per = 1.0 / esp_rom_get_cpu_ticks_per_us() / std::max<uint32_t>(g_perf.frames, 1);
  line += fmt::format("[32x perf]   msh2={:.1f}ms ssh2={:.1f}ms sync_total={:.1f}ms\n", pd_stat_sh2_cycles[0] * us_per / 1000,
                      pd_stat_sh2_cycles[1] * us_per / 1000, pd_stat_sh2_cycles[2] * us_per / 1000);
  pd_stat_sh2_cycles[0] = pd_stat_sh2_cycles[1] = pd_stat_sh2_cycles[2] = 0;
  const uint32_t n = std::max<uint32_t>(g_perf.frames, 1);
  line += fmt::format("[32x perf]   accesses={}/frame wait={:.1f}ms lag={} throttles={}/frame wait={:.1f}ms\n",
                      pd_stat_par[0] / n, pd_stat_par[1] * us_per / 1000,
                      pd_stat_par[0] ? pd_stat_par[2] / pd_stat_par[0] : 0, pd_stat_par[3] / n,
                      pd_stat_par[4] * us_per / 1000);
  const auto vs = Tab5Emu::get().video_stats(true);
  line += fmt::format("[32x perf]   barriers={}/frame wait={:.1f}ms | sh2 task idle={:.1f}ms asleep={:.1f}ms | md frame={:.1f}ms | video (core 1) convert={:.1f}ms blit={:.1f}ms per frame\n",
                      pd_stat_par[5] / n, pd_stat_par[6] * us_per / 1000, g_sh2_idle_cycles.exchange(0) * us_per / 1000,
                      g_sh2_sleep_cycles.exchange(0) * us_per / 1000, g_md_frame_cycles.exchange(0) * us_per / 1000,
                      vs.convert_us / 1000.0 / n, vs.blit_us / 1000.0 / n);
  line += fmt::format("[32x perf]   catch-up={:.1f}ms park={:.1f}ms | frame syncs: lag avg={} max={} (m68k cycles) | "
                      "queued writes={}/frame full={}\n",
                      pd_stat_par[9] * us_per / 1000, pd_stat_par[8] * us_per / 1000,
                      pd_stat_par[5] ? pd_stat_par[11] / pd_stat_par[5] : 0, pd_stat_par[10], pd_stat_par[12] / n,
                      pd_stat_par[13]);
  memset(pd_stat_par, 0, sizeof(pd_stat_par));
  line += cache_counters_line(n);
  {
    const uint32_t wc = g_sh2_work_cycles.exchange(0), wi = g_sh2_work_insns.exchange(0);
    line += fmt::format("[32x perf]   sh2 thread working {:.1f}ms/frame at {:.2f} insns/cycle\n", wc * us_per / 1000,
                        wc ? double(wi) / wc : 0.0);
  }
  {
    const uint32_t sl = g_sh2_sleeps.exchange(0), to = g_sh2_timeouts.exchange(0), wk = g_sh2_wakes.exchange(0);
    const uint32_t wus = g_sh2_wake_us.exchange(0), wmax = g_sh2_wake_max.exchange(0);
    line += fmt::format("[32x perf]   sh2 sleeps={:.1f}/frame (timeouts {}) kicked wakes={:.1f}/frame latency avg={}us "
                        "max={}us total={:.2f}ms/frame | main->md avg={}us max={}us | md->main avg={}us max={}us\n",
                        double(sl) / n, to, double(wk) / n, wk ? wus / wk : 0, wmax, wus / 1000.0 / n,
                        g_md_wake_us / n, g_md_wake_max, g_main_wake_us / n, g_main_wake_max);
    g_md_wake_us = g_md_wake_max = g_main_wake_us = g_main_wake_max = 0;
  }
  {
    // every task's share of the window (run-time counter deltas), busiest first
    static std::vector<std::pair<TaskHandle_t, uint32_t>> prev;
    std::vector<TaskStatus_t> st(uxTaskGetNumberOfTasks() + 8);
    uint32_t total = 0;
    st.resize(uxTaskGetSystemState(st.data(), st.size(), &total));
    std::vector<std::pair<uint32_t, const TaskStatus_t *>> busy;
    std::vector<std::pair<TaskHandle_t, uint32_t>> next;
    for (const auto &t : st) {
      uint32_t before = t.ulRunTimeCounter;
      for (const auto &p : prev)
        if (p.first == t.xHandle)
          before = p.second;
      next.push_back({t.xHandle, t.ulRunTimeCounter});
      busy.push_back({t.ulRunTimeCounter - before, &t});
    }
    prev.swap(next);
    std::sort(busy.begin(), busy.end(), [](auto &a, auto &b) { return a.first > b.first; });
    line += "[32x perf]   tasks:";
    for (size_t i = 0; i < busy.size() && i < 14; i++)
      if (busy[i].first > secs * 1e6 * 0.002)
        line += fmt::format(" {}({},p{})={:.1f}%", busy[i].second->pcTaskName,
                            busy[i].second->xCoreID > 1 ? -1 : (int)busy[i].second->xCoreID,
                            (unsigned)busy[i].second->uxCurrentPriority, 100.0 * busy[i].first / (secs * 1e6));
    line += "\n";
  }
  {
    // the 68k's busiest 32X registers (a15000 + offset)
    std::vector<std::pair<uint32_t, int>> top;
    for (int w = 0; w < 2; w++)
      for (int i = 0; i < 0x100; i++)
        if (pd_stat_acc[w][i])
          top.push_back({pd_stat_acc[w][i], (w << 16) | (i * 2)});
    std::sort(top.begin(), top.end(), [](auto &x, auto &y) { return x.first > y.first; });
    line += "[32x perf]   busiest:";
    for (size_t i = 0; i < std::min<size_t>(top.size(), 8); i++)
      line += fmt::format(" {}{:03x}={}/f", (top[i].second >> 16) ? "w" : "r", top[i].second & 0xffff,
                          top[i].first / n);
    line += "\n";
    memset(pd_stat_acc, 0, sizeof(pd_stat_acc));
  }
#endif
  fmt::print("{}", line);
  if (g_perf_log.size() < 16 * 1024)
    g_perf_log += line;
  g_perf = {.start_us = now};
}
} // namespace

/////////////////////////////////////////////////////////////////////////////
// Sampling profiler (idf.py -DPD_PROFILE=1 build): each core's PC at each
// tick while it runs the game's task there (core 0: the SH-2s, core 1: the
// rest), recompiled code included; /sdcard/saves/32x_prof.txt at the end,
// with the hot recompiled code (32x_tc.bin) and its blocks (pd_dump_debug)
/////////////////////////////////////////////////////////////////////////////
#if PD_PROFILE
#include <esp_freertos_hooks.h>
#include <riscv/csr.h>
namespace {
constexpr int PROF_SLOTS = 16384;
struct ProfSlot {
  uint32_t key, count; // key: pc | core
};
ProfSlot *g_prof = nullptr;
struct ProfCore {
  volatile uint32_t total, drc, other_task, dropped;
};
ProfCore g_prof_core[2];
volatile bool g_prof_on = false;
TaskHandle_t g_prof_task[2] = {};
uint32_t g_prof_tc0 = 0, g_prof_tc1 = 0;

void IRAM_ATTR prof_sample(int core) {
  if (!g_prof_on)
    return;
  auto &c = g_prof_core[core];
  c.total = c.total + 1;
  if (!g_prof_task[core] || xTaskGetCurrentTaskHandle() != g_prof_task[core]) {
    c.other_task = c.other_task + 1;
    return;
  }
  const uint32_t pc = RV_READ_CSR(mepc);
  if (pc >= g_prof_tc0 && pc < g_prof_tc1)
    c.drc = c.drc + 1;
  const uint32_t key = pc | core;
  const uint32_t h = (key >> 1) * 2654435761u;
  for (int i = 0; i < 16; i++) {
    auto &s = g_prof[(h + i) & (PROF_SLOTS - 1)];
    if (s.key == key) {
      s.count++;
      return;
    }
    if (!s.key) {
      s.key = key;
      s.count = 1;
      return;
    }
  }
  c.dropped = c.dropped + 1;
}
void IRAM_ATTR prof_tick0() { prof_sample(0); }
void IRAM_ATTR prof_tick1() { prof_sample(1); }

// the timeline: (us, event | core << 8) records from both cores, the last
// TRACE_N of a run, to /sdcard/saves/32x_trace.bin at the end
constexpr uint32_t TRACE_N = 1u << 18;
enum { PD_TR_FRAME = 9 }; // (as in pico_int.h)
struct TraceRec {
  uint32_t us, ev;
};
TraceRec *g_trace = nullptr;
std::atomic<uint32_t> g_trace_n{0};
} // namespace
extern "C" void pd_trace(int ev) {
  TraceRec *t = g_trace; // (once: the dump at the end clears it)
  if (!t)
    return;
  const uint32_t i = g_trace_n.fetch_add(1, std::memory_order_relaxed);
  t[i & (TRACE_N - 1)] = {static_cast<uint32_t>(esp_timer_get_time()),
                          static_cast<uint32_t>(ev) | (static_cast<uint32_t>(esp_cpu_get_core_id()) << 8)};
}
namespace {

void prof_start() {
  static bool registered = false;
  if (!g_trace)
    g_trace = static_cast<TraceRec *>(heap_caps_malloc(TRACE_N * sizeof(TraceRec), MALLOC_CAP_SPIRAM));
  g_trace_n = 0;
  if (!g_prof)
    g_prof = static_cast<ProfSlot *>(heap_caps_calloc(PROF_SLOTS, sizeof(ProfSlot), MALLOC_CAP_SPIRAM));
  if (!g_prof)
    return;
  memset(g_prof, 0, PROF_SLOTS * sizeof(ProfSlot));
  memset((void *)g_prof_core, 0, sizeof(g_prof_core));
  if (!registered) {
    esp_register_freertos_tick_hook_for_cpu(prof_tick0, 0);
    esp_register_freertos_tick_hook_for_cpu(prof_tick1, 1);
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
    for (int c = 0; c < 2; c++)
      fprintf(f, "core %d total %lu drc %lu other_task %lu dropped %lu\n", c, (unsigned long)g_prof_core[c].total,
              (unsigned long)g_prof_core[c].drc, (unsigned long)g_prof_core[c].other_task,
              (unsigned long)g_prof_core[c].dropped);
    fprintf(f, "tcache %08lx %08lx\n", (unsigned long)g_prof_tc0, (unsigned long)g_prof_tc1);
    for (int i = 0; i < PROF_SLOTS && g_prof[i].count; i++)
      fprintf(f, "%08lx %d %lu\n", (unsigned long)(g_prof[i].key & ~1u), (int)(g_prof[i].key & 1),
              (unsigned long)g_prof[i].count);
    fclose(f);
  }
  // the recompiled code around the hot spots, and the generated helpers at
  // the start of the cache: records of (address, 2 KB)
  if (FILE *f = fopen("/sdcard/saves/32x_tc.bin", "wb")) {
    std::vector<uint32_t> pages;
    for (uint32_t a = g_prof_tc0; a < g_prof_tc0 + 16 * 1024 && a < g_prof_tc1; a += 2048)
      pages.push_back(a);
    for (int i = 0; i < PROF_SLOTS && g_prof[i].count >= 2; i++) {
      const uint32_t pc = g_prof[i].key & ~1u;
      if (pc < g_prof_tc0 || pc >= g_prof_tc1)
        continue;
      const uint32_t pg = g_prof_tc0 + ((pc - g_prof_tc0) & ~2047u);
      for (uint32_t a : {pg - 2048, pg, pg + 2048})
        if (a >= g_prof_tc0 && a + 2048 <= g_prof_tc1)
          pages.push_back(a);
    }
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    for (uint32_t a : pages) {
      fwrite(&a, 4, 1, f);
      fwrite(reinterpret_cast<const void *>(a), 1, 2048, f);
    }
    fclose(f);
  }
  pd_dump_debug();
  if (g_trace) {
    TraceRec *t = g_trace;
    g_trace = nullptr; // (no more records)
    vTaskDelay(1);
    const uint32_t n = g_trace_n.load(), cnt = std::min(n, TRACE_N);
    if (FILE *f = fopen("/sdcard/saves/32x_trace.bin", "wb")) {
      for (uint32_t i = n - cnt; i != n; i++)
        fwrite(&t[i & (TRACE_N - 1)], sizeof(TraceRec), 1, f);
      fclose(f);
    }
    heap_caps_free(t);
  }
  heap_caps_free(g_prof);
  g_prof = nullptr;
}
} // namespace
#endif

/////////////////////////////////////////////////////////////////////////////
// Two cores: the SH-2s on core 0 (their own task; the main task only waits
// for frames), the rest of the console (68000, Z80, VDP, sound) on core 1
// next to the video task. The SH-2s chase the 68000, which waits for them
// whenever it touches 32X state (see P32X_SH2_THREAD in pico/32x/32x.c).
/////////////////////////////////////////////////////////////////////////////
namespace {
// A worker task and its wake-ups: FreeRTOS's task notifications, or (an SDK
// core) the SDK's task and a binary semaphore
struct Worker {
#if defined(EMU_SDK_CORE_BUILD)
  emu::sdk::task::Task *task = nullptr;
  emu::sdk::sync::Semaphore *wake = nullptr;
#else
  TaskHandle_t task = nullptr;
#endif
  explicit operator bool() const { return task != nullptr; }
};
void notify(Worker &w) {
#if defined(EMU_SDK_CORE_BUILD)
  emu::sdk::sync::give(w.wake);
#else
  xTaskNotifyGive(w.task);
#endif
}
// (on the worker's own task) true if woken before the timeout
bool wait_notify(Worker &w, uint32_t ms) {
#if defined(EMU_SDK_CORE_BUILD)
  return emu::sdk::sync::take(w.wake, ms == UINT32_MAX ? emu::sdk::sync::kForever : ms * 1000);
#else
  return ulTaskNotifyTake(pdTRUE, ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(ms)) != 0;
#endif
}
bool start_worker(Worker &w, void (*entry)(void *), const char *name, uint32_t stack, UBaseType_t priority, int cpu) {
#if defined(EMU_SDK_CORE_BUILD)
  w.wake = emu::sdk::sync::semaphore(1, 0);
  if (!w.wake)
    return false;
  // (the SDK's priorities are relative to the caller's)
  w.task = emu::sdk::task::start(name, entry, nullptr, stack, int32_t(priority) - int32_t(uxTaskPriorityGet(nullptr)), cpu,
                                 emu::sdk::memory::Kind::Psram);
  if (!w.task) {
    emu::sdk::sync::destroy(w.wake);
    w.wake = nullptr;
  }
  return w.task != nullptr;
#else
  return xTaskCreatePinnedToCoreWithCaps(entry, name, stack, nullptr, priority, &w.task, cpu,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS ||
         (w.task = nullptr, false);
#endif
}
// the end of a worker's entry: a task whose stack was allocated with caps
// cannot delete itself, so it parks; an SDK task returns (join frees it)
void park_worker() {
#if !defined(EMU_SDK_CORE_BUILD)
  vTaskSuspend(nullptr);
#endif
}
void join_worker(Worker &w) {
#if defined(EMU_SDK_CORE_BUILD)
  emu::sdk::task::join(w.task);
  emu::sdk::sync::destroy(w.wake);
  w.wake = nullptr;
#else
  while (eTaskGetState(w.task) != eSuspended)
    vTaskDelay(1);
  vTaskDeleteWithCaps(w.task);
#endif
  w.task = nullptr;
}

Worker g_sh2_task;
UBaseType_t g_main_priority = ESP_TASK_MAIN_PRIO; // the main task's, while no 32X game runs
std::atomic<bool> g_sh2_quit{false};
std::atomic<bool> g_sh2_sleeping{false};
// spins (empty polls) before the thread blocks: work is posted every
// scanline while a game runs, so it rarely sleeps then
constexpr int SH2_IDLE_SPINS = 2000;

void sh2_task(void *) {
  int idle = 0;
#if PD_PROFILE
  uint32_t idle_since = 0;
#endif
  while (!g_sh2_quit.load(std::memory_order_relaxed)) {
#if PD_PROFILE
    const uint32_t w0 = esp_cpu_get_cycle_count(), i0 = RV_READ_CSR(minstret);
    const int worked = pd_par_work();
    if (worked) {
      g_sh2_work_cycles += esp_cpu_get_cycle_count() - w0;
      g_sh2_work_insns += RV_READ_CSR(minstret) - i0;
    }
    if (worked) {
#else
    if (pd_par_work()) {
#endif
#if PD_PROFILE
      if (idle)
        g_sh2_idle_cycles += esp_cpu_get_cycle_count() - idle_since;
#endif
      idle = 0;
      continue;
    }
#if PD_PROFILE
    if (!idle)
      idle_since = esp_cpu_get_cycle_count();
#endif
    if (++idle < SH2_IDLE_SPINS)
      continue;
    g_sh2_sleeping.store(true, std::memory_order_seq_cst);
#if PD_PROFILE
    const uint32_t s0 = esp_cpu_get_cycle_count();
    g_sh2_idle_cycles += s0 - idle_since;
#endif
#if PD_PROFILE
    g_sh2_sleeps++;
    const int64_t slept_us = esp_timer_get_time();
    if (!pd_par_pending() && !g_sh2_quit.load() && !wait_notify(g_sh2_task, 50))
      g_sh2_timeouts++;
    if (const int64_t k = g_kick_us.exchange(0)) {
      // (a kick from before this sleep, while it was still flagged asleep, left
      // its notification pending: from when it went to sleep then)
      const uint32_t lat = esp_timer_get_time() - std::max(k, slept_us);
      g_sh2_wakes++;
      g_sh2_wake_us += lat;
      if (lat > g_sh2_wake_max)
        g_sh2_wake_max = lat;
    }
#else
    if (!pd_par_pending() && !g_sh2_quit.load())
      wait_notify(g_sh2_task, 50);
#endif
    g_sh2_sleeping.store(false, std::memory_order_relaxed);
#if PD_PROFILE
    g_sh2_sleep_cycles += esp_cpu_get_cycle_count() - s0;
#endif
    idle = 0;
  }
  park_worker(); // (stop_sh2_task() frees it)
}

bool start_sh2_task() {
  if (!pd_par_available() || g_sh2_task)
    return bool(g_sh2_task);
  g_sh2_quit = false;
  // above the main task, which only waits for the frames meanwhile and runs
  // at the bottom while the game does (it blocks when it runs out of work, so
  // the main task gets its turn); the USB and input tasks preempt both. The
  // stack in PSRAM: from the internal heap it can land in the slow LP SRAM
  // once another game has fragmented the HP SRAM (as the other cores' tasks)
  g_main_priority = uxTaskPriorityGet(nullptr);
  vTaskPrioritySet(nullptr, ESP_TASK_MAIN_PRIO);
  if (!start_worker(g_sh2_task, sh2_task, "sh2", 8 * 1024, ESP_TASK_MAIN_PRIO + 1, 0)) {
    vTaskPrioritySet(nullptr, g_main_priority);
    return false;
  }
  return true;
}

void stop_sh2_task() {
  if (!g_sh2_task)
    return;
  pd_par_stop();
  g_sh2_quit = true;
  notify(g_sh2_task);
  join_worker(g_sh2_task);
  vTaskPrioritySet(nullptr, g_main_priority);
}

// the emulation thread: one frame per request from run_32x_rom()
Worker g_md_task;
SemaphoreHandle_t g_md_done = nullptr;
std::atomic<bool> g_md_quit{false};
uint16_t g_md_pad = 0;
uint16_t *g_md_frame = nullptr;

void md_task(void *) {
  while (true) {
    wait_notify(g_md_task, UINT32_MAX);
    if (g_md_quit.load())
      break;
#if PD_PROFILE
    {
      const uint32_t lat = esp_timer_get_time() - g_req_us;
      g_md_wake_us += lat;
      g_md_wake_max = std::max(g_md_wake_max, lat);
    }
#endif
    if (pd_is_32x() && g_sh2_task)
      pd_par_start(); // (once the game started the 32X; no-op after that)
#if PD_PROFILE
    const uint32_t c0 = esp_cpu_get_cycle_count();
#endif
#if PD_PROFILE
    pd_trace(PD_TR_FRAME);
#endif
    pd_run_frame(g_md_pad, g_md_frame);
#if PD_PROFILE
    g_md_frame_cycles += esp_cpu_get_cycle_count() - c0;
    g_done_us = esp_timer_get_time();
#endif
    xSemaphoreGive(g_md_done);
  }
  xSemaphoreGive(g_md_done);
  park_worker(); // (stop_md_task() frees it)
}

bool start_md_task() {
  if (!g_md_done)
    g_md_done = xSemaphoreCreateBinary();
  g_md_quit = false;
  // core 1 below the video task (20), which preempts it to present a frame;
  // the stack in PSRAM (internal RAM is short; the core's state is there too)
  return g_md_done && start_worker(g_md_task, md_task, "md", 16 * 1024, 5, 1);
}

void stop_md_task() {
  if (!g_md_task)
    return;
  g_md_quit = true;
  notify(g_md_task);
  xSemaphoreTake(g_md_done, portMAX_DELAY);
  // (it gives g_md_done just before it parks, on the other core)
  join_worker(g_md_task);
#if defined(EMU_SDK_CORE_BUILD)
  // (a core leaves nothing of the firmware's behind: made again next game)
  vSemaphoreDelete(g_md_done);
  g_md_done = nullptr;
#endif
}

void run_frame(uint16_t pad, uint16_t *frame) {
  if (!g_md_task) {
    if (pd_is_32x() && g_sh2_task)
      pd_par_start();
    pd_run_frame(pad, frame);
    return;
  }
  g_md_pad = pad;
  g_md_frame = frame;
#if PD_PROFILE
  g_req_us = esp_timer_get_time();
#endif
  notify(g_md_task);
  xSemaphoreTake(g_md_done, portMAX_DELAY);
#if PD_PROFILE
  const uint32_t lat = esp_timer_get_time() - g_done_us;
  g_main_wake_us += lat;
  g_main_wake_max = std::max(g_main_wake_max, lat);
#endif
}
} // namespace

extern "C" void pd_par_kick(void) {
  if (g_sh2_sleeping.load(std::memory_order_seq_cst) && g_sh2_task) {
#if PD_PROFILE
    int64_t none = 0;
    g_kick_us.compare_exchange_strong(none, esp_timer_get_time());
#endif
    notify(g_sh2_task);
  }
}

/////////////////////////////////////////////////////////////////////////////
// PicoDrive's platform hooks
/////////////////////////////////////////////////////////////////////////////

extern "C" {
#if defined(EMU_SDK_CORE_BUILD)
// the ROM arena: the core's scratch block (set_32x_arena(), from its start)
static uint8_t *g_arena = nullptr;
static size_t g_arena_size = 0;
static uint8_t *rom_arena(size_t size) { return size <= g_arena_size ? g_arena : nullptr; }
static size_t rom_arena_size() { return g_arena_size; }
#else
static uint8_t *rom_arena(size_t size) { return Tab5Emu::get().rom_arena(size); }
static size_t rom_arena_size() { return Tab5Emu::rom_arena_size(); }
#endif
void *plat_mmap(unsigned long addr, size_t size, int need_exec, int is_fixed) {
  if (addr == 0x02000000 && !g_rom_in_arena && size <= rom_arena_size()) {
    // the cartridge: into the ROM arena reserved at boot
    if ((g_rom_in_arena = rom_arena(size))) {
      g_rom_bytes = size;
      memset(g_rom_in_arena, 0, size);
      return g_rom_in_arena;
    }
  }
  return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// (grown memory reads as zeros, as mremap() gives: past the end of a ROM)
void *plat_mremap(void *ptr, size_t oldsize, size_t newsize) {
  if (ptr && ptr == g_rom_in_arena) {
    if (newsize <= rom_arena_size() && !g_tcache_in_arena) {
      if (newsize > oldsize)
        memset(g_rom_in_arena + oldsize, 0, newsize - oldsize);
      g_rom_bytes = newsize;
      return ptr;
    }
    auto *p = static_cast<uint8_t *>(heap_caps_malloc(newsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (p) {
      memcpy(p, ptr, std::min(oldsize, newsize));
      if (newsize > oldsize)
        memset(p + oldsize, 0, newsize - oldsize);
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
#if defined(EMU_SDK_CORE_BUILD)
  // (the SDK's code memory: not the scratch block, which is not that)
  g_tcache = emu::sdk::memory::alloc_code(size, 128);
  fmt::print("32x: {} KB code cache at {}\n", size / 1024, g_tcache);
  return g_tcache;
#endif
  const size_t used = (g_rom_bytes + 4095) & ~size_t(4095);
  if (g_rom_in_arena && used + size <= rom_arena_size()) {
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
#if defined(EMU_SDK_CORE_BUILD)
  emu::sdk::memory::sync_code(start, static_cast<uint8_t *>(end) - static_cast<uint8_t *>(start));
  return;
#else
  const uint32_t a = reinterpret_cast<uint32_t>(start) & ~63u;
  const uint32_t size = ((reinterpret_cast<uint32_t>(end) + 63) & ~63u) - a;
  if (!size)
    return;
  cache_ll_l1_writeback_dcache_addr(CACHE_LL_ID_ALL, a, size);
  cache_ll_l1_invalidate_icache_addr(CACHE_LL_ID_ALL, a, size);
  asm volatile("fence.i" ::: "memory");
#endif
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
  // the recompiler's code cache now, while a failure can still end the load
  // (the core asks for it once the game turns the 32X on, and goes on with
  // none: it would write code at address 0)
  if (pd_load(rom_path.c_str()) || !plat_mem_get_for_drc(DRC_TCACHE_SIZE)) {
    fmt::print("32x: can't start '{}'\n", rom_path);
    pd_deinit();
    return false;
  }
  // (no stretching without its buffers: the sound just has gaps when slow)
  if (g_stretch.init() && !g_stretch_out)
    g_stretch_out = static_cast<int16_t *>(heap_caps_malloc(STRETCH_OUT_FRAMES * 4, MALLOC_CAP_SPIRAM));
  g_audio_last_us = 0;
  emu.palette(nullptr);
  emu.audio_sample_rate(SOUND_RATE);
#if !defined(EMU_SDK_CORE_BUILD)
  emu.audio_max_wait_ms(30);
#endif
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
  // the md task without the sh2 task runs both on core 1; the sh2 task alone
  // would leave the 68000 on the main task under it on core 0, waiting for it
  if (start_sh2_task() && !start_md_task())
    stop_sh2_task();
  if (!g_sh2_task || !g_md_task)
    fmt::print("32x: one core (sh2 task {}, md task {})\n", bool(g_sh2_task), bool(g_md_task));
  g_initialized = true;
#if PD_PROFILE
  g_prof_task[0] = g_sh2_task ? g_sh2_task.task : xTaskGetCurrentTaskHandle();
  g_prof_task[1] = g_md_task.task;
  prof_start();
#endif
  fmt::print("32x: '{}' loaded ({}), psram free {}, internal free {}\n", rom_path, pd_is_pal() ? "PAL" : "NTSC",
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM), heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  return true;
}

void reset_32x() {
  if (g_initialized) {
    pd_reset();
    g_stretch_reset = true;
  }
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
  run_frame(pad_bits(), draw ? reinterpret_cast<uint16_t *>(dst) : nullptr);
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
  g_stretch_reset = true;
  return pd_state(std::string(save_path).c_str(), 0) == 0;
}

bool save_32x(std::string_view save_path) {
  if (!g_initialized || save_path.empty())
    return false;
  return pd_state(std::string(save_path).c_str(), 1) == 0;
}

uint32_t frames_32x() { return g_frames; }

bool running_32x() { return g_initialized; }

#if defined(EMU_SDK_CORE_BUILD)
void set_32x_arena(uint8_t *arena, size_t bytes) {
  g_arena = arena;
  g_arena_size = bytes;
}
#endif

void set_32x_run_ahead(bool on) {
  // (the 16000 m68k cycles measured: Star Wars Arcade 39 -> 43 fps)
  constexpr int RUN_AHEAD_LINES = 33;
  pd_par_set_ahead(on ? RUN_AHEAD_LINES : 0);
  fmt::print("32x: run-ahead {}\n", on ? "on" : "off");
}

std::span<uint8_t> get_32x_video_buffer() {
  if (!g_initialized || !g_last_frame)
    return {};
  return {g_last_frame, static_cast<size_t>(W * g_height * 2)};
}

void deinit_32x() {
  if (!g_initialized)
    return;
  g_initialized = false;
#if !defined(EMU_SDK_CORE_BUILD) // (a core does not write into the firmware's saves folder)
  if (FILE *f = fopen("/sdcard/saves/32x_perf.txt", "w")) {
    fputs(g_perf_log.c_str(), f);
    fclose(f);
  }
#endif
  std::string().swap(g_perf_log); // (its buffer too: it would split the PSRAM heap)
  stop_sh2_task();
  stop_md_task();
#if PD_PROFILE
  prof_dump(); // (with the cores' tasks gone: it walks the recompiler's tables)
#endif
  pd_deinit();
#if defined(EMU_SDK_CORE_BUILD)
  emu::sdk::memory::free(g_tcache);
#else
  if (!g_tcache_in_arena)
    heap_caps_free(g_tcache);
#endif
  g_tcache = nullptr;
  g_tcache_in_arena = false;
  BoxEmu::get().audio_sample_rate(48000);
  g_stretch.release();
  heap_caps_free(g_stretch_out);
  g_stretch_out = nullptr;
  g_last_frame = nullptr;
}
