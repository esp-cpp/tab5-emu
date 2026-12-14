// The game cores' code overlay (overlay.ld, include/overlay.h): executing
// from flash, every core's code is linked at one PSRAM address and the one a
// game needs is copied there from its slot in flash when it launches.
#include "overlay.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_SPIRAM_XIP_FROM_PSRAM

bool tab5_overlay_load(const char *core) {
  (void)core;
  return true;
}

const char *tab5_overlay_loaded(void) { return ""; }

void tab5_overlay_release(const char *core) { (void)core; }

#else

#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mmu_map.h"
#include "esp_timer.h"

static const char *TAG = "overlay";

typedef void (*ctor_fn)(void);

// linker symbols (overlay.ld): the shared PSRAM range, and per core its slot
// in flash, its code size (the symbol's value) and its constructor table
extern uint8_t _tab5_ovl_start[], _tab5_ovl_end[];
// TPM's own range (overlay.ld): virtual addresses above the heap's, mapped
// onto heap pages while it is loaded
extern uint8_t _tab5_dyn_start[], _tab5_dyn_end[];
#define TAB5_OVL_SYMBOLS(name)                                                                                        \
  extern const uint8_t _tab5_ovl_##name##_lma[];                                                                       \
  extern const char _tab5_ovl_##name##_size[];                                                                         \
  extern const ctor_fn _tab5_ovl_ctors_##name##_start[], _tab5_ovl_ctors_##name##_end[];
TAB5_OVL_SYMBOLS(gba)
TAB5_OVL_SYMBOLS(snes)
TAB5_OVL_SYMBOLS(genesis)
TAB5_OVL_SYMBOLS(doom)
TAB5_OVL_SYMBOLS(nes)
TAB5_OVL_SYMBOLS(gbc)
TAB5_OVL_SYMBOLS(sms)
TAB5_OVL_SYMBOLS(msx)
TAB5_OVL_SYMBOLS(pico8)
TAB5_OVL_SYMBOLS(jk)
TAB5_OVL_SYMBOLS(darkforces)
TAB5_OVL_SYMBOLS(mgs)
TAB5_OVL_SYMBOLS(scummvm)
TAB5_OVL_SYMBOLS(picodrive)
TAB5_OVL_SYMBOLS(tpm)

typedef struct {
  const char *name;
  const uint8_t *lma;
  size_t size;
  const ctor_fn *ctors, *ctors_end;
} member_t;

#define TAB5_OVL_MEMBER(n)                                                                                            \
  {#n, _tab5_ovl_##n##_lma, (size_t)(uintptr_t)_tab5_ovl_##n##_size, _tab5_ovl_ctors_##n##_start,                     \
   _tab5_ovl_ctors_##n##_end}

static int s_loaded = -1;
static uint16_t s_constructed; // bit per member: its constructors have run

static int find(const char *core, member_t *out) {
  const member_t members[] = {
      TAB5_OVL_MEMBER(gba),   TAB5_OVL_MEMBER(snes),  TAB5_OVL_MEMBER(genesis), TAB5_OVL_MEMBER(doom),
      TAB5_OVL_MEMBER(nes),   TAB5_OVL_MEMBER(gbc),   TAB5_OVL_MEMBER(sms),     TAB5_OVL_MEMBER(msx),
      TAB5_OVL_MEMBER(pico8), TAB5_OVL_MEMBER(jk),    TAB5_OVL_MEMBER(darkforces), TAB5_OVL_MEMBER(mgs),
      TAB5_OVL_MEMBER(scummvm), TAB5_OVL_MEMBER(picodrive), TAB5_OVL_MEMBER(tpm),
  };
  _Static_assert(sizeof(members) / sizeof(members[0]) <= 8 * sizeof(s_constructed), "one bit per member");
  for (int i = 0; i < (int)(sizeof(members) / sizeof(members[0])); i++) {
    if (strcmp(core, members[i].name) == 0) {
      *out = members[i];
      return i;
    }
  }
  return -1;
}

static const char *s_loaded_name = "";

#define DYN_PAGE (64 * 1024) // the MMU's page
static void *s_dyn_pages;    // the heap block mapped at _tab5_dyn_start, or NULL
static size_t s_dyn_span;

static size_t dyn_span(void) { return ((size_t)(_tab5_dyn_end - _tab5_dyn_start) + DYN_PAGE - 1) & ~(size_t)(DYN_PAGE - 1); }

// TPM: a heap block (physically contiguous: the heap maps PSRAM linearly),
// mapped a second time at the code's linked address, filled from its slot
static bool dyn_load(const member_t *m, int i) {
  if (s_dyn_pages) {
    return true;
  }
  const int64_t t0 = esp_timer_get_time();
  const size_t span = dyn_span();
  void *pages = heap_caps_aligned_alloc(DYN_PAGE, span, MALLOC_CAP_SPIRAM);
  if (!pages) {
    ESP_LOGE(TAG, "%s: no %u KB of PSRAM for its code (largest block %u KB)", m->name, (unsigned)(span / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    return false;
  }
  esp_paddr_t paddr = 0;
  mmu_target_t target;
  void *at = NULL;
  esp_err_t err = esp_mmu_vaddr_to_paddr(pages, &paddr, &target);
  if (err == ESP_OK) {
    err = esp_mmu_map_virt((esp_vaddr_t)(uintptr_t)_tab5_dyn_start, paddr, span, MMU_TARGET_PSRAM0,
                           // (the driver's bookkeeping: an executable block may not say 8-bit; the
                           // MMU entry itself has no such bits, and the code's tables read fine)
                           MMU_MEM_CAP_EXEC | MMU_MEM_CAP_READ | MMU_MEM_CAP_32BIT, 0, &at);
  }
  if (err != ESP_OK || at != _tab5_dyn_start) {
    ESP_LOGE(TAG, "%s: could not map its code at %p: %s", m->name, _tab5_dyn_start, esp_err_to_name(err));
    if (err == ESP_OK) {
      esp_mmu_unmap(at);
    }
    heap_caps_free(pages);
    return false;
  }
  // written through the heap's mapping: to PSRAM, and nothing stale cached
  // for the code's (both cores' instruction caches included)
  memcpy(pages, m->lma, m->size);
  esp_cache_msync(pages, span, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
  esp_cache_msync(_tab5_dyn_start, span, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
  __asm__ volatile("fence.i" ::: "memory");
  s_dyn_pages = pages;
  s_dyn_span = span;
  const int64_t t1 = esp_timer_get_time();
  if (!(s_constructed & (1u << i))) {
    s_constructed |= 1u << i;
    for (const ctor_fn *c = m->ctors; c < m->ctors_end; c++) {
      (*c)();
    }
  }
  ESP_LOGI(TAG, "%s: %u KB of code mapped in %lld ms (%u constructors)", m->name, (unsigned)(m->size / 1024),
           (t1 - t0) / 1000, (unsigned)(m->ctors_end - m->ctors));
  return true;
}

void tab5_overlay_release(const char *core) {
  if (strcmp(core, "tpm") != 0 || !s_dyn_pages) {
    return;
  }
  esp_cache_msync(_tab5_dyn_start, s_dyn_span, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
  esp_mmu_unmap(_tab5_dyn_start);
  heap_caps_free(s_dyn_pages);
  s_dyn_pages = NULL;
  ESP_LOGI(TAG, "%s: %u KB of code unmapped", core, (unsigned)(s_dyn_span / 1024));
}

bool tab5_overlay_load(const char *core) {
  member_t m;
  const int i = find(core, &m);
  if (i < 0) {
    ESP_LOGE(TAG, "no core '%s' in the overlay", core);
    return false;
  }
  if (m.lma && strcmp(m.name, "tpm") == 0) {
    return dyn_load(&m, i);
  }
  if (i == s_loaded) {
    return true;
  }
  const size_t capacity = (size_t)(_tab5_ovl_end - _tab5_ovl_start);
  if (m.size > capacity) { // the linker makes the range the largest member's size
    ESP_LOGE(TAG, "%s: %u bytes of code, more than the overlay's %u", core, (unsigned)m.size, (unsigned)capacity);
    return false;
  }
  const int64_t t0 = esp_timer_get_time();
  s_loaded = -1;
  s_loaded_name = "";
  memcpy(_tab5_ovl_start, m.lma, m.size);
  // the code was written through the data cache: write it back to PSRAM, and
  // drop every cached line of the whole range (both cores' instruction caches
  // included, which may still hold the previous core's code)
  esp_cache_msync(_tab5_ovl_start, capacity,
                  ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  __asm__ volatile("fence.i" ::: "memory");
  s_loaded = i;
  s_loaded_name = m.name;
  const int64_t t1 = esp_timer_get_time();
  if (!(s_constructed & (1u << i))) {
    // the core's static constructors, once per boot (its data persists)
    s_constructed |= 1u << i;
    for (const ctor_fn *c = m.ctors; c < m.ctors_end; c++) {
      (*c)();
    }
  }
  ESP_LOGI(TAG, "%s: %u KB of code loaded in %lld ms (%u constructors)", core, (unsigned)(m.size / 1024),
           (t1 - t0) / 1000, (unsigned)(m.ctors_end - m.ctors));
  return true;
}

const char *tab5_overlay_loaded(void) { return s_loaded_name; }

#endif
