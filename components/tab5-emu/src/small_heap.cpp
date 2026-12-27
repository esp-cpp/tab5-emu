#include "small_heap.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_heap_caps_init.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/heap_align_hw.h"
#include "heap_memory_layout.h"

namespace {
constexpr size_t kBytes = 512 * 1024; // (Dark Forces, the most of all games, has 350 KB)
constexpr size_t kLargest = 4096;
// a capability only this heap has (a bit ESP-IDF gives no meaning), so nothing
// else is handed out from it
constexpr uint32_t kCap = 1u << 27;
static_assert((kCap & (MALLOC_CAP_INVALID | MALLOC_CAP_SPIRAM | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT |
                       MALLOC_CAP_SPIRAM_NO_ENC)) == 0);

// (.bss in PSRAM: beside the general heap, not inside it)
EXT_RAM_BSS_ATTR alignas(16) uint8_t s_memory[kBytes];
std::atomic<bool> s_enabled{false};
} // namespace

namespace small_heap {
void enable() {
  if (s_enabled.load()) {
    return;
  }
  const uint32_t caps[SOC_MEMORY_TYPE_NO_PRIOS] = {kCap, 0, 0};
  const auto start = reinterpret_cast<intptr_t>(s_memory);
  const esp_err_t err = heap_caps_add_region_with_caps(caps, start, start + kBytes);
  if (err != ESP_OK) {
    ESP_LOGE("small_heap", "no heap for small blocks: %s", esp_err_to_name(err));
    return;
  }
  s_enabled.store(true);
}
std::size_t free_bytes() { return heap_caps_get_free_size(kCap); }
} // namespace small_heap

// Every way to allocate (malloc() and new, heap_caps_malloc(), ..calloc(),
// ..aligned_alloc(), ..realloc() and their _prefer kinds) ends in these four of
// ESP-IDF's: wrapped (the linker's --wrap, CMakeLists.txt). Not only malloc():
// the USB host driver asks heap_caps_*() for its data about a device.
extern "C" {
void *__real_heap_caps_aligned_alloc_base(size_t alignment, size_t size, uint32_t caps);
void *__real_heap_caps_realloc_base(void *ptr, size_t size, uint32_t caps);
}

namespace {
bool wanted(size_t size, uint32_t caps) {
  // (not what PSRAM cannot be: internal, executable, a DMA engine's descriptors)
  return size && size <= kLargest &&
         !(caps & (MALLOC_CAP_INTERNAL | MALLOC_CAP_EXEC | MALLOC_CAP_DMA_DESC_AHB | MALLOC_CAP_DMA_DESC_AXI)) &&
         s_enabled.load(std::memory_order_relaxed);
}
// from the small blocks' heap, with the alignment and size that caps ask for
// (whole cache lines, for DMA); null when it is full
void *small_alloc(size_t alignment, size_t size, uint32_t caps) {
  caps |= MALLOC_CAP_SPIRAM; // (its alignment: the L2 cache's lines)
  esp_heap_adjust_alignment_to_hw(&alignment, &size, &caps);
  return __real_heap_caps_aligned_alloc_base(alignment, size, kCap);
}
} // namespace

extern "C" {
void *__wrap_heap_caps_aligned_alloc_base(size_t alignment, size_t size, uint32_t caps) {
  if (!wanted(size, caps)) {
    return __real_heap_caps_aligned_alloc_base(alignment, size, caps);
  }
  if (caps & MALLOC_CAP_SPIRAM) {
    void *p = small_alloc(alignment, size, caps);
    return p ? p : __real_heap_caps_aligned_alloc_base(alignment, size, caps);
  }
  // any memory will do: internal RAM first, as ever, and in PSRAM's place this
  void *p = __real_heap_caps_aligned_alloc_base(alignment, size, caps);
  if (esp_ptr_external_ram(p)) {
    if (void *q = small_alloc(alignment, size, caps)) {
      heap_caps_free(p);
      return q;
    }
  }
  return p;
}

void *__wrap_heap_caps_malloc_base(size_t size, uint32_t caps) {
  return __wrap_heap_caps_aligned_alloc_base(sizeof(void *), size, caps);
}

void *__wrap_heap_caps_calloc_base(size_t n, size_t size, uint32_t caps) {
  size_t bytes;
  if (__builtin_mul_overflow(n, size, &bytes)) {
    return nullptr;
  }
  void *p = __wrap_heap_caps_aligned_alloc_base(sizeof(void *), bytes, caps);
  return p ? memset(p, 0, bytes) : nullptr;
}

void *__wrap_heap_caps_realloc_base(void *ptr, size_t size, uint32_t caps) {
  if (!ptr) {
    return __wrap_heap_caps_aligned_alloc_base(sizeof(void *), size, caps);
  }
  // (cache-aligned ones are left to ESP-IDF: rare)
  if (wanted(size, caps) && !(caps & (MALLOC_CAP_CACHE_ALIGNED | MALLOC_CAP_DMA | MALLOC_CAP_SIMD)) &&
      ((caps & MALLOC_CAP_SPIRAM) || esp_ptr_external_ram(ptr))) {
    // (moves one of the general heap's here; when there is no room, ptr is as
    // it was)
    if (void *p = __real_heap_caps_realloc_base(ptr, size, kCap)) {
      return p;
    }
  }
  return __real_heap_caps_realloc_base(ptr, size, caps);
}
}
