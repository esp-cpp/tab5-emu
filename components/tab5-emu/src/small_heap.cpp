#include "small_heap.hpp"

#include <atomic>
#include <cstdint>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_heap_caps_init.h"
#include "esp_log.h"
#include "heap_memory_layout.h"

namespace {
constexpr size_t kBytes = 384 * 1024;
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

// malloc() and calloc(), realloc(): ESP-IDF's libc calls these (the linker's
// --wrap, CMakeLists.txt)
extern "C" {
void *__real_heap_caps_malloc_default(size_t size);
void *__real_heap_caps_realloc_default(void *ptr, size_t size);

void *__wrap_heap_caps_malloc_default(size_t size) {
  if (size && size <= kLargest && s_enabled.load(std::memory_order_relaxed)) {
    if (void *p = heap_caps_malloc(size, kCap)) {
      return p;
    }
  }
  return __real_heap_caps_malloc_default(size);
}

void *__wrap_heap_caps_realloc_default(void *ptr, size_t size) {
  if (!ptr) {
    return __wrap_heap_caps_malloc_default(size);
  }
  // (moves one of the general heap's here; when there is no room, ptr is as
  // it was)
  if (size && size <= kLargest && s_enabled.load(std::memory_order_relaxed)) {
    if (void *p = heap_caps_realloc(ptr, size, kCap)) {
      return p;
    }
  }
  return __real_heap_caps_realloc_default(ptr, size);
}
}
