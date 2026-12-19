// Quake's music for the Quake core: the CD's tracks as files (the 2021
// release's <game>/music/trackNN.ogg, or the .wav tools/convert_music.py makes
// of them). A track is decoded on a task of its own on the second CPU (the
// engine has the first) into a ring of 16-bit stereo, which the sound task
// mixes into what it plays, at the output rate and bgmvolume. IMA ADPCM WAV
// at 22050 Hz costs ~3% of that CPU; the 2021 release's Ogg Vorbis (44.1 kHz,
// stb_vorbis) ~80%.
//
// One producer (the decode task) and one consumer (the sound task) share the
// ring; the engine's task asks for tracks (play, stop, pause, volume).
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "emu/sdk.hpp"
#include "quake_sdk.h"
#include "stb_vorbis.h"

namespace sdk = emu::sdk;

namespace {

constexpr uint32_t kRingFrames = 1u << 15;    // 0.74 s at 44.1 kHz (a power of two)
constexpr uint32_t kChunkFrames = 4096;       // per decode call (more than an IMA block)
constexpr uint32_t kVorbisBytes = 640 * 1024; // stb_vorbis's memory (the 2021 tracks need ~250 KB)
constexpr uint32_t kStackBytes = 24 * 1024;
constexpr auto kInfo = sdk::console::Level::Info;
constexpr auto kError = sdk::console::Level::Error;

// ---------------------------------------------------------------------------
// IMA ADPCM WAV (tools/convert_music.py): 4 bits a sample, blocks of
// block_align bytes holding samples_per_block frames
// ---------------------------------------------------------------------------

const int16_t kImaStep[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
const int8_t kImaIndex[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

struct Ima {
  FILE *f = nullptr;
  int channels = 0;
  uint32_t rate = 0;
  uint32_t block_align = 0, samples_per_block = 0;
  long data_start = 0, data_end = 0;
  uint8_t *block = nullptr;
};

uint32_t le16(const uint8_t *p) { return p[0] | (p[1] << 8); }
uint32_t le32(const uint8_t *p) { return le16(p) | (le16(p + 2) << 16); }

void ima_close(Ima &w) {
  if (w.f) {
    fclose(w.f);
  }
  sdk::memory::free(w.block);
  w = {};
}

bool ima_open(Ima &w, const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    return false;
  }
  uint8_t hdr[12];
  if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
    fclose(f);
    return false;
  }
  bool have_fmt = false;
  uint8_t chunk[8];
  while (fread(chunk, 1, 8, f) == 8) {
    const uint32_t size = le32(chunk + 4);
    const long here = ftell(f);
    // (a size past the 2 GB a long reaches is no WAV's: it would seek back)
    if (here < 0 || size > 0x7FFFFFF0u - static_cast<uint32_t>(here)) {
      break;
    }
    const long next = here + static_cast<long>(size + (size & 1));
    if (!memcmp(chunk, "fmt ", 4)) {
      uint8_t fmt[20] = {};
      if (fread(fmt, 1, std::min<size_t>(size, sizeof(fmt)), f) < 16) {
        break;
      }
      w.channels = static_cast<int>(le16(fmt + 2));
      w.rate = le32(fmt + 4);
      w.block_align = le16(fmt + 12);
      w.samples_per_block = size >= 20 ? le16(fmt + 18) : 0;
      if (le16(fmt) != 0x11 || le16(fmt + 14) != 4 || (w.channels != 1 && w.channels != 2) ||
          w.block_align <= 4u * w.channels || w.rate == 0) {
        sdk::console::print(kError, "Quake music: %s is not IMA ADPCM (format 0x%x, %u bits, %d channels)", path,
                            static_cast<unsigned>(le16(fmt)), static_cast<unsigned>(le16(fmt + 14)), w.channels);
        break;
      }
      // (the samples the block's data holds: 8 a channel per 4 bytes, plus the header's)
      const uint32_t most = (w.block_align - 4 * w.channels) / (4 * w.channels) * 8 + 1;
      if (w.samples_per_block == 0 || w.samples_per_block > most) {
        w.samples_per_block = most;
      }
      if (w.samples_per_block > kChunkFrames) {
        sdk::console::print(kError, "Quake music: %s has %u frames a block (at most %u)", path,
                            static_cast<unsigned>(w.samples_per_block), static_cast<unsigned>(kChunkFrames));
        break;
      }
      have_fmt = true;
    } else if (!memcmp(chunk, "data", 4) && have_fmt) {
      w.block = static_cast<uint8_t *>(sdk::memory::alloc(w.block_align, sdk::memory::Kind::Psram, 0));
      if (!w.block) {
        break;
      }
      w.f = f;
      w.data_start = ftell(f);
      w.data_end = w.data_start + static_cast<long>(size);
      return true;
    }
    if (fseek(f, next, SEEK_SET) != 0) {
      break;
    }
  }
  fclose(f);
  w = {};
  return false;
}

inline int16_t ima_sample(int nibble, int32_t &predictor, int &index) {
  const int step = kImaStep[index];
  int diff = step >> 3;
  if (nibble & 1) diff += step >> 2;
  if (nibble & 2) diff += step >> 1;
  if (nibble & 4) diff += step;
  if (nibble & 8) diff = -diff;
  predictor = std::clamp<int32_t>(predictor + diff, -32768, 32767);
  index = std::clamp(index + kImaIndex[nibble], 0, 88);
  return static_cast<int16_t>(predictor);
}

// one block into out (stereo): the frames it held, 0 at the end of the data
uint32_t ima_block(Ima &w, int16_t *out) {
  const long at = ftell(w.f);
  if (at < 0 || at >= w.data_end) {
    return 0;
  }
  const size_t want = std::min<size_t>(w.block_align, static_cast<size_t>(w.data_end - at));
  const size_t n = fread(w.block, 1, want, w.f);
  const int ch = w.channels;
  if (n < static_cast<size_t>(4 * ch)) {
    return 0;
  }
  int32_t pred[2] = {0, 0};
  int index[2] = {0, 0};
  for (int c = 0; c < ch; c++) {
    const uint8_t *h = w.block + 4 * c;
    pred[c] = static_cast<int16_t>(le16(h));
    index[c] = std::min<int>(h[2], 88);
    out[c] = static_cast<int16_t>(pred[c]);
  }
  if (ch == 1) {
    out[1] = out[0];
  }
  uint32_t frames = 1;
  const uint8_t *p = w.block + 4 * ch;
  const uint8_t *end = w.block + n;
  // per channel 4 bytes (8 samples) at a time, the channels interleaved
  while (p + 4 * ch <= end && frames + 8 <= w.samples_per_block) {
    for (int c = 0; c < ch; c++) {
      for (int i = 0; i < 8; i++) {
        const int nibble = (p[4 * c + (i >> 1)] >> ((i & 1) * 4)) & 0x0F;
        const int16_t v = ima_sample(nibble, pred[c], index[c]);
        out[2 * (frames + i) + c] = v;
        if (ch == 1) {
          out[2 * (frames + i) + 1] = v;
        }
      }
    }
    frames += 8;
    p += 4 * ch;
  }
  return frames;
}

// ---------------------------------------------------------------------------
// the streamer
// ---------------------------------------------------------------------------

struct Music {
  // the engine's request, under `lock`: what to play (empty: nothing)
  std::mutex lock;
  std::string path;
  bool loop = false;
  std::atomic<uint32_t> request{0}; // one more for each play() / stop()

  std::atomic<bool> playing{false}; // a track asked for (the mixer mixes)
  std::atomic<bool> paused{false};
  std::atomic<bool> quit{false};
  sdk::task::Task *task = nullptr;

  // the ring: the decode task writes at w, the sound task reads at r
  int16_t *ring = nullptr;
  std::atomic<uint32_t> w{0}, r{0};
  // a new track's start in the ring (bits 0-15) and a count (16-31): the
  // mixer goes there, past what is left of the track before
  std::atomic<uint32_t> start{0};
  std::atomic<uint32_t> rate{44100}; // the samples' rate from `start` on

  // the mixer's (the sound task's)
  uint32_t mixer_start = 0;
  uint32_t mixer_rate = 44100; // (rate's, taken when the mixer reaches its start)
  uint32_t phase = 0;          // 16.16, between ring frames r and r + 1

  // the decode task's
  Ima ima;
  stb_vorbis *vorbis = nullptr;
  char *vorbis_memory = nullptr;
  int16_t *chunk = nullptr;
};
// (the engine's task's, and the decode task's it starts; the sound task gets
// it once it is whole, through `mixed`, and has it until it is joined)
Music *m = nullptr;
std::atomic<Music *> mixed{nullptr};
// bgmvolume, kept from before a track plays (config.cfg sets it)
std::atomic<int32_t> volume256{256};

uint32_t ring_used(uint32_t w, uint32_t r) { return (w - r) & (kRingFrames - 1); }

void close_track() {
  ima_close(m->ima);
  if (m->vorbis) {
    stb_vorbis_close(m->vorbis);
    m->vorbis = nullptr;
  }
}

bool open_track(const std::string &path) {
  // (the .wav tools/convert_music.py makes, if it is there)
  if (path.size() > 4 && path.compare(path.size() - 4, 4, ".wav") == 0) {
    if (!ima_open(m->ima, path.c_str())) {
      return false;
    }
    m->rate = m->ima.rate;
    sdk::console::print(kInfo, "Quake music: %s (IMA ADPCM, %u Hz, %d channels)", path.c_str(),
                        static_cast<unsigned>(m->ima.rate), m->ima.channels);
    return true;
  }
  if (!m->vorbis_memory) {
    m->vorbis_memory = static_cast<char *>(sdk::memory::alloc(kVorbisBytes, sdk::memory::Kind::Psram, 0));
    if (!m->vorbis_memory) {
      sdk::console::print(kError, "Quake music: no memory for the Ogg Vorbis decoder");
      return false;
    }
  }
  int error = 0;
  stb_vorbis_alloc alloc = {m->vorbis_memory, static_cast<int>(kVorbisBytes)};
  m->vorbis = stb_vorbis_open_filename(path.c_str(), &error, &alloc);
  if (!m->vorbis) {
    sdk::console::print(kError, "Quake music: could not open %s (stb_vorbis error %d)", path.c_str(), error);
    return false;
  }
  const stb_vorbis_info info = stb_vorbis_get_info(m->vorbis);
  m->rate = info.sample_rate;
  sdk::console::print(kInfo,
                      "Quake music: %s (Ogg Vorbis, %u Hz, %d channels; tools/convert_music.py makes it a .wav "
                      "that costs far less to play)",
                      path.c_str(), info.sample_rate, info.channels);
  return true;
}

// a chunk of the track (stereo) into m->chunk: its frames, 0 at its end
uint32_t decode_chunk() {
  if (m->ima.f) {
    uint32_t got = 0;
    while (got + m->ima.samples_per_block <= kChunkFrames) {
      const uint32_t n = ima_block(m->ima, m->chunk + 2 * got);
      if (n == 0) {
        break;
      }
      got += n;
    }
    return got;
  }
  if (m->vorbis) {
    const int n = stb_vorbis_get_samples_short_interleaved(m->vorbis, 2, m->chunk, 2 * kChunkFrames);
    return n > 0 ? static_cast<uint32_t>(n) : 0;
  }
  return 0;
}

bool rewind_track() {
  if (m->ima.f) {
    return fseek(m->ima.f, m->ima.data_start, SEEK_SET) == 0;
  }
  return m->vorbis && stb_vorbis_seek_start(m->vorbis);
}

void decode_task(void *) {
  uint32_t seen = 0;
  bool loop = false, open = false;
  while (!m->quit) {
    const uint32_t request = m->request.load();
    if (request != seen) {
      seen = request;
      std::string path;
      {
        std::lock_guard<std::mutex> lk(m->lock);
        path = m->path;
        loop = m->loop;
      }
      close_track();
      open = !path.empty() && open_track(path);
      // the mixer skips what is left of the track before
      const uint32_t w = m->w.load(std::memory_order_relaxed);
      m->start.store(((m->start.load(std::memory_order_relaxed) + 0x10000) & 0xFFFF0000) | w,
                     std::memory_order_release);
      continue;
    }
    if (!open || kRingFrames - 1 - ring_used(m->w, m->r.load(std::memory_order_acquire)) < kChunkFrames) {
      sdk::timer::sleep_us(open ? 10000 : 20000);
      continue;
    }
    uint32_t got = decode_chunk();
    if (got == 0 && loop && rewind_track()) {
      got = decode_chunk();
    }
    if (got == 0) {
      close_track();
      open = false;
      continue;
    }
    uint32_t w = m->w.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < got; i++) {
      memcpy(m->ring + 2 * w, m->chunk + 2 * i, 4);
      w = (w + 1) & (kRingFrames - 1);
    }
    m->w.store(w, std::memory_order_release);
  }
  close_track();
}

} // namespace

extern "C" {

int qsdk_music_play(const char *path, int loop) {
  if (!m) {
    m = new Music;
    m->ring = static_cast<int16_t *>(sdk::memory::alloc(kRingFrames * 4, sdk::memory::Kind::Psram, 0));
    m->chunk = static_cast<int16_t *>(sdk::memory::alloc(kChunkFrames * 4, sdk::memory::Kind::Psram, 0));
    // (below the engine, on the CPU it does not use; its stack in PSRAM: the
    // internal RAM is the firmware's)
    if (m->ring && m->chunk) {
      m->task = sdk::task::start("quake_music", decode_task, nullptr, kStackBytes, -1, 1, sdk::memory::Kind::Psram);
    }
    if (!m->task) {
      sdk::console::print(kError, "Quake music: no memory for the music task");
      qsdk_music_shutdown(); // (the sound task never had it)
      return 0;
    }
    mixed.store(m, std::memory_order_release);
  }
  {
    std::lock_guard<std::mutex> lk(m->lock);
    m->path = path;
    m->loop = loop != 0;
  }
  m->paused = false;
  m->playing = true;
  m->request++;
  return 1;
}

void qsdk_music_stop(void) {
  if (!m) {
    return;
  }
  m->playing = false;
  {
    std::lock_guard<std::mutex> lk(m->lock);
    m->path.clear();
  }
  m->request++;
}

void qsdk_music_pause(int paused) {
  if (m) {
    m->paused = paused != 0;
  }
}

void qsdk_music_volume(float volume) {
  volume256 = static_cast<int32_t>(std::clamp(volume, 0.0f, 1.0f) * 256.0f + 0.5f);
}

void qsdk_music_mix(int16_t *stereo, int frames, int rate) {
  Music *const mm = mixed.load(std::memory_order_acquire);
  if (!mm || rate <= 0) {
    return;
  }
  const uint32_t start = mm->start.load(std::memory_order_acquire);
  if (start != mm->mixer_start) {
    // a new track: past what is left of the one before, at its own rate
    mm->mixer_start = start;
    mm->mixer_rate = mm->rate.load(std::memory_order_relaxed);
    mm->r.store(start & 0xFFFF, std::memory_order_release);
    mm->phase = 0;
  }
  if (!mm->playing || mm->paused) {
    return;
  }
  const uint32_t w = mm->w.load(std::memory_order_acquire);
  if (mm->start.load(std::memory_order_acquire) != start) {
    return; // (a new track began meanwhile: the next call goes to it)
  }
  const int32_t volume = volume256;
  const uint32_t step =
      static_cast<uint32_t>((static_cast<uint64_t>(mm->mixer_rate) << 16) / static_cast<uint32_t>(rate));
  const uint32_t r = mm->r.load(std::memory_order_relaxed);
  const uint32_t avail = ring_used(w, r);
  uint32_t pos = mm->phase;
  for (int i = 0; i < frames; i++) {
    const uint32_t at = pos >> 16;
    if (at + 1 >= avail) {
      break; // (the decoder is behind, or the track ended: silence)
    }
    const int16_t *a = mm->ring + 2 * ((r + at) & (kRingFrames - 1));
    const int16_t *b = mm->ring + 2 * ((r + at + 1) & (kRingFrames - 1));
    int32_t left, right;
    if (step == 0x20000) {
      // (exactly twice the output rate, the 2021 release's 44.1 kHz tracks:
      // the two frames' mean, not every other one)
      left = (a[0] + b[0]) >> 1;
      right = (a[1] + b[1]) >> 1;
    } else {
      // (15 bits of the phase: (b - a) * frac stays within 32 bits)
      const int32_t frac = static_cast<int32_t>((pos & 0xFFFF) >> 1);
      left = a[0] + (((b[0] - a[0]) * frac) >> 15);
      right = a[1] + (((b[1] - a[1]) * frac) >> 15);
    }
    if (volume > 0) {
      const int32_t mixed_left = stereo[2 * i] + ((left * volume) >> 8);
      const int32_t mixed_right = stereo[2 * i + 1] + ((right * volume) >> 8);
      stereo[2 * i] = static_cast<int16_t>(std::clamp<int32_t>(mixed_left, -32768, 32767));
      stereo[2 * i + 1] = static_cast<int16_t>(std::clamp<int32_t>(mixed_right, -32768, 32767));
    }
    pos += step;
  }
  // (a step of more than two frames may end past what there is: no further)
  const uint32_t advance = pos >> 16;
  if (advance >= avail) {
    mm->r.store(w, std::memory_order_release);
    mm->phase = 0;
  } else {
    mm->r.store((r + advance) & (kRingFrames - 1), std::memory_order_release);
    mm->phase = pos & 0xFFFF;
  }
}

void qsdk_music_shutdown(void) {
  // (the sound task joined before this, or it never had the streamer)
  mixed.store(nullptr, std::memory_order_release);
  if (!m) {
    return;
  }
  if (m->task) {
    m->quit = true;
    sdk::task::join(m->task);
  }
  close_track();
  sdk::memory::free(m->vorbis_memory);
  sdk::memory::free(m->chunk);
  sdk::memory::free(m->ring);
  delete m;
  m = nullptr;
}

} // extern "C"
