// LVGL allocator (LV_USE_CUSTOM_MALLOC): everything LVGL allocates goes to
// PSRAM. Its objects, styles and strings are small (~50 bytes on average),
// which the system allocator would otherwise keep in internal RAM; the GUI
// alone cost ~45 KB of it, and internal RAM is what the emulators and the
// SD / USB DMA buffers compete for.
//
// The small ones have a heap of their own. In the common one a block that
// LVGL makes (or only grows, such as the display's list of events) while a game
// has its memory lies behind the game's, and stays there when the game is gone:
// one of 12 bytes left the next game 13 MB in one piece instead of 22.
#include <sdkconfig.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <multi_heap.h>

#include <lvgl.h>

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM

#define LV_PSRAM_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

// the small blocks' heap: when it is full they go to the common one too
#define SMALL_HEAP_BYTES (384 * 1024) // (the launcher and a pause menu use 180 KB)
#define SMALL_MOST 2048 // (bigger ones, pictures above all, come and go)

static multi_heap_handle_t small_heap;
static uintptr_t small_start, small_end;
static portMUX_TYPE small_lock = portMUX_INITIALIZER_UNLOCKED;

static bool is_small(const void *p) { return (uintptr_t)p >= small_start && (uintptr_t)p < small_end; }

void lv_mem_init(void) {
  void *block = heap_caps_malloc(SMALL_HEAP_BYTES, LV_PSRAM_CAPS);
  small_heap = block ? multi_heap_register(block, SMALL_HEAP_BYTES) : NULL;
  if (small_heap) {
    multi_heap_set_lock(small_heap, &small_lock);
    small_start = (uintptr_t)block;
    small_end = small_start + SMALL_HEAP_BYTES;
  }
}

void lv_mem_deinit(void) {}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes) {
  LV_UNUSED(mem);
  LV_UNUSED(bytes);
  return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool) { LV_UNUSED(pool); }

void *lv_malloc_core(size_t size) {
  void *p = small_heap && size <= SMALL_MOST ? multi_heap_malloc(small_heap, size) : NULL;
  if (!p) p = heap_caps_malloc(size, LV_PSRAM_CAPS);
  return p ? p : malloc(size);
}

void *lv_realloc_core(void *p, size_t new_size) {
  if (!p) return lv_malloc_core(new_size);
  if (is_small(p)) {
    void *q = new_size <= SMALL_MOST ? multi_heap_realloc(small_heap, p, new_size) : NULL;
    if (q) return q;
    q = lv_malloc_core(new_size); // (grown out of it, or it is full)
    if (q) {
      const size_t had = multi_heap_get_allocated_size(small_heap, p);
      memcpy(q, p, had < new_size ? had : new_size);
      multi_heap_free(small_heap, p);
    }
    return q;
  }
  void *q = heap_caps_realloc(p, new_size, LV_PSRAM_CAPS);
  return q ? q : realloc(p, new_size);
}

void lv_free_core(void *p) {
  if (is_small(p)) multi_heap_free(small_heap, p);
  else heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p) {
  multi_heap_info_t info;
  heap_caps_get_info(&info, LV_PSRAM_CAPS);
  mon_p->total_size = info.total_free_bytes + info.total_allocated_bytes;
  mon_p->free_size = info.total_free_bytes;
  mon_p->free_biggest_size = info.largest_free_block;
  mon_p->free_cnt = info.free_blocks;
  mon_p->used_cnt = info.allocated_blocks;
  mon_p->used_pct = mon_p->total_size ? (uint8_t)(100 - (100ULL * mon_p->free_size) / mon_p->total_size) : 0;
  mon_p->frag_pct = mon_p->free_size ? (uint8_t)(100 - (100ULL * mon_p->free_biggest_size) / mon_p->free_size) : 0;
  mon_p->max_used = 0;
}

lv_result_t lv_mem_test_core(void) { return LV_RESULT_OK; }

#endif // LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM
