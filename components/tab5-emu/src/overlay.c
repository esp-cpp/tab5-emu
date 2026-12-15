// The game cores' code overlay (overlay.ld, include/overlay.h): executing
// from flash, every core's code is linked at one PSRAM address and the one a
// game needs is read there from its file on the SD card when it launches.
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

const char *tab5_overlay_error(void) { return ""; }

int tab5_overlay_core_files(char *dir, unsigned dir_size) {
  if (dir_size) {
    dir[0] = '\0';
  }
  return 0;
}

bool tab5_overlay_core_file(int i, const char **core, unsigned *file_size) {
  (void)i;
  (void)core;
  (void)file_size;
  return false;
}

void tab5_overlay_release(const char *core) { (void)core; }

void tab5_overlay_report(void) {}

#else

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mmu_map.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"

static const char *TAG = "overlay";

// why the last load failed, for the launcher and the USB link (logged too)
static char s_error[256];

static void fail(const char *core, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(s_error, sizeof s_error, fmt, ap);
  va_end(ap);
  ESP_LOGE(TAG, "%s: %s", core, s_error);
}

// a path on the card as the player sees it: from the card's root
static const char *on_card(const char *path) {
  return strncmp(path, "/sdcard/", 8) == 0 ? path + 8 : path;
}

// (what fixes a missing core file, or another build's)
#define COPY_HINT " An update with emulink or the web console copies this firmware's core files there."

typedef void (*ctor_fn)(void);

// linker symbols (overlay.ld): the shared PSRAM range, and per core its code
// size (the symbol's value) and its constructor table
extern uint8_t _tab5_ovl_start[], _tab5_ovl_end[];
// TPM's own range (overlay.ld): virtual addresses above the heap's, mapped
// onto heap pages while it is loaded
extern uint8_t _tab5_dyn_start[], _tab5_dyn_end[];
#define TAB5_OVL_SYMBOLS(name)                                                                                        \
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
  size_t size;
  const ctor_fn *ctors, *ctors_end;
} member_t;

#define TAB5_OVL_MEMBER(n)                                                                                            \
  {#n, (size_t)(uintptr_t)_tab5_ovl_##n##_size, _tab5_ovl_ctors_##n##_start, _tab5_ovl_ctors_##n##_end}

static int s_loaded = -1;
static uint16_t s_constructed; // bit per member: its constructors have run

#define N_MEMBERS 15

static const member_t s_members[N_MEMBERS] = {
    TAB5_OVL_MEMBER(gba),   TAB5_OVL_MEMBER(snes),  TAB5_OVL_MEMBER(genesis), TAB5_OVL_MEMBER(doom),
    TAB5_OVL_MEMBER(nes),   TAB5_OVL_MEMBER(gbc),   TAB5_OVL_MEMBER(sms),     TAB5_OVL_MEMBER(msx),
    TAB5_OVL_MEMBER(pico8), TAB5_OVL_MEMBER(jk),    TAB5_OVL_MEMBER(darkforces), TAB5_OVL_MEMBER(mgs),
    TAB5_OVL_MEMBER(scummvm), TAB5_OVL_MEMBER(picodrive), TAB5_OVL_MEMBER(tpm),
};
_Static_assert(N_MEMBERS <= 8 * sizeof(s_constructed), "one bit per member");

static int find(const char *core, member_t *out) {
  for (int i = 0; i < N_MEMBERS; i++) {
    if (strcmp(core, s_members[i].name) == 0) {
      *out = s_members[i];
      return i;
    }
  }
  return -1;
}

static bool is_tpm(const member_t *m) { return strcmp(m->name, "tpm") == 0; }

// where a core's code runs: the shared range, or TPM's own
static uintptr_t link_address(const member_t *m) {
  return is_tpm(m) ? (uintptr_t)_tab5_dyn_start : (uintptr_t)_tab5_ovl_start;
}

// -- the core files (tools/overlay_image.py writes them) ------------------------
// /sdcard/cores/<the first 8 hex digits of the app's ELF SHA-256>/<core>.bin:
// a 512-byte header (one sector: the code that follows starts on a sector
// boundary, so the card reads it straight into place), then the core's
// linked bytes. A file fits only the link it was made by: its code calls
// the rest of the firmware at that link's addresses.
#define CORE_DIR "/sdcard/cores"
#define CORE_MAGIC "TAB5CORE"
#define CORE_FORMAT 1
#define CORE_HEADER_SIZE 512
#define CORE_CHUNK (64 * 1024)

typedef struct {
  char magic[8];
  uint32_t format;
  uint32_t header_size;
  uint8_t elf_sha256[32]; // the firmware's (esp_app_desc_t::app_elf_sha256)
  uint32_t address;       // where the code is linked
  uint32_t size;          // its bytes, after the header
  uint32_t crc32;         // of those (zlib's CRC-32)
  char name[16];          // the core
} core_header_t;
_Static_assert(sizeof(core_header_t) <= CORE_HEADER_SIZE, "the header fits its sector");

static void core_dir(char *out, size_t n) {
  const uint8_t *sha = esp_app_get_description()->app_elf_sha256;
  snprintf(out, n, CORE_DIR "/%02x%02x%02x%02x", sha[0], sha[1], sha[2], sha[3]);
}

static void core_path(char *out, size_t n, const char *core) {
  char dir[32];
  core_dir(dir, sizeof dir);
  snprintf(out, n, "%s/%s.bin", dir, core);
}

static const char k_other_build[] = "made for another firmware build";

// why a header does not fit this firmware's member, or NULL
static const char *header_problem(const core_header_t *h, const member_t *m) {
  if (memcmp(h->magic, CORE_MAGIC, sizeof h->magic) != 0) {
    return "not a core file";
  }
  if (h->format != CORE_FORMAT || h->header_size != CORE_HEADER_SIZE) {
    return "a core file of another format";
  }
  if (memcmp(h->elf_sha256, esp_app_get_description()->app_elf_sha256, sizeof h->elf_sha256) != 0) {
    return k_other_build;
  }
  if (strncmp(h->name, m->name, sizeof h->name) != 0) {
    return "another core's file";
  }
  if (h->address != link_address(m) || h->size != m->size) {
    return "another link of this core";
  }
  return NULL;
}

// opens a member's file and checks its header: the descriptor (at the code),
// or -1 (logged)
static int open_core(const member_t *m, core_header_t *h, char *path, size_t path_size) {
  core_path(path, path_size, m->name);
  const int fd = open(path, O_RDONLY);
  if (fd < 0) {
    fail(m->name, "Its core file, %s, is not on the SD card." COPY_HINT, on_card(path));
    return -1;
  }
  const char *problem = read(fd, h, CORE_HEADER_SIZE) == CORE_HEADER_SIZE ? header_problem(h, m) : "too short";
  if (problem) {
    fail(m->name, "Its core file, %s, is %s.%s", on_card(path), problem,
         problem == k_other_build ? COPY_HINT : "");
    close(fd);
    return -1;
  }
  return fd;
}

// a member's code from its file into dst (its range, or for TPM the heap
// pages mapped there), checked against the file's CRC
static bool read_core(const member_t *m, uint8_t *dst, size_t span, int64_t *read_us, int64_t *crc_us) {
  char path[64];
  core_header_t *h = heap_caps_aligned_alloc(64, CORE_HEADER_SIZE, MALLOC_CAP_DMA);
  if (!h) {
    fail(m->name, "No memory to read its core file.");
    return false;
  }
  const int fd = open_core(m, h, path, sizeof path);
  const uint32_t crc_expected = h->crc32;
  heap_caps_free(h);
  if (fd < 0) {
    return false;
  }
  // nothing of the range may be dirty in the cache before (a write-back
  // would land on what the card's DMA writes)
  esp_cache_msync(dst, span, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE |
                                 ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  const int64_t t0 = esp_timer_get_time();
  size_t done = 0;
  while (done < m->size) {
    const size_t want = m->size - done < CORE_CHUNK ? m->size - done : CORE_CHUNK;
    const ssize_t got = read(fd, dst + done, want);
    if (got <= 0) {
      break;
    }
    done += (size_t)got;
  }
  close(fd);
  // and after: what reached the range through the CPU (the file system copies
  // a partial last sector, and the driver bounces what it cannot DMA) is in
  // dirty cache lines -- written back, not dropped -- and nothing stale stays
  esp_cache_msync(dst, span, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE |
                                 ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  const int64_t t1 = esp_timer_get_time();
  if (done != m->size) {
    fail(m->name, "Its core file, %s, could not be read (%u of %u bytes).", on_card(path), (unsigned)done,
         (unsigned)m->size);
    return false;
  }
  const uint32_t crc = esp_rom_crc32_le(0, dst, m->size);
  const int64_t t2 = esp_timer_get_time();
  if (crc != crc_expected) {
    fail(m->name,
         "Its core file, %s, is damaged (CRC %08lx, its header says %08lx). Delete it and copy this firmware's "
         "core files again (emulink or the web console).",
         on_card(path), (unsigned long)crc, (unsigned long)crc_expected);
    return false;
  }
  *read_us = t1 - t0;
  *crc_us = t2 - t1;
  return true;
}

static void construct(const member_t *m, int i) {
  if (!(s_constructed & (1u << i))) {
    // the core's static constructors, once per boot (its data persists)
    s_constructed |= 1u << i;
    for (const ctor_fn *c = m->ctors; c < m->ctors_end; c++) {
      (*c)();
    }
  }
}

static const char *s_loaded_name = "";

#define DYN_PAGE (64 * 1024) // the MMU's page
static void *s_dyn_pages;    // the heap block mapped at _tab5_dyn_start, or NULL
static size_t s_dyn_span;

static size_t dyn_span(void) { return ((size_t)(_tab5_dyn_end - _tab5_dyn_start) + DYN_PAGE - 1) & ~(size_t)(DYN_PAGE - 1); }

// TPM: a heap block (physically contiguous: the heap maps PSRAM linearly),
// mapped a second time at the code's linked address, filled from its file
static bool dyn_load(const member_t *m, int i) {
  if (s_dyn_pages) {
    return true;
  }
  const size_t span = dyn_span();
  void *pages = heap_caps_aligned_alloc(DYN_PAGE, span, MALLOC_CAP_SPIRAM);
  if (!pages) {
    fail(m->name, "No %u KB of PSRAM for its code (the largest block is %u KB).", (unsigned)(span / 1024),
         (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    return false;
  }
  int64_t read_us = 0, crc_us = 0;
  if (!read_core(m, pages, span, &read_us, &crc_us)) {
    heap_caps_free(pages);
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
    fail(m->name, "Its code could not be mapped at %p (%s).", _tab5_dyn_start, esp_err_to_name(err));
    if (err == ESP_OK) {
      esp_mmu_unmap(at);
    }
    heap_caps_free(pages);
    return false;
  }
  // nothing stale cached for the code's addresses (both cores' instruction
  // caches included)
  esp_cache_msync(_tab5_dyn_start, span, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
  __asm__ volatile("fence.i" ::: "memory");
  s_dyn_pages = pages;
  s_dyn_span = span;
  construct(m, i);
  ESP_LOGI(TAG, "%s: %u KB of code read in %lld ms (+%lld ms CRC) and mapped (%u constructors)", m->name,
           (unsigned)(m->size / 1024), read_us / 1000, crc_us / 1000, (unsigned)(m->ctors_end - m->ctors));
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
  s_error[0] = '\0';
  member_t m;
  const int i = find(core, &m);
  if (i < 0) {
    fail(core, "This firmware has no core '%s'.", core);
    return false;
  }
  if (is_tpm(&m)) {
    return dyn_load(&m, i);
  }
  if (i == s_loaded) {
    return true;
  }
  const size_t capacity = (size_t)(_tab5_ovl_end - _tab5_ovl_start);
  if (m.size > capacity) { // the linker makes the range the largest member's size
    fail(core, "Its %u bytes of code are more than the overlay's %u.", (unsigned)m.size, (unsigned)capacity);
    return false;
  }
  s_loaded = -1;
  s_loaded_name = "";
  int64_t read_us = 0, crc_us = 0;
  // (the whole range: both cores' instruction caches may still hold the
  // previous core's code anywhere in it)
  if (!read_core(&m, _tab5_ovl_start, capacity, &read_us, &crc_us)) {
    return false;
  }
  __asm__ volatile("fence.i" ::: "memory");
  s_loaded = i;
  s_loaded_name = m.name;
  construct(&m, i);
  ESP_LOGI(TAG, "%s: %u KB of code read in %lld ms (+%lld ms CRC, %u constructors)", core, (unsigned)(m.size / 1024),
           read_us / 1000, crc_us / 1000, (unsigned)(m.ctors_end - m.ctors));
  return true;
}

const char *tab5_overlay_loaded(void) { return s_loaded_name; }

const char *tab5_overlay_error(void) { return s_error; }

int tab5_overlay_core_files(char *dir, unsigned dir_size) {
  core_dir(dir, dir_size);
  return N_MEMBERS;
}

bool tab5_overlay_core_file(int i, const char **core, unsigned *file_size) {
  if (i < 0 || i >= N_MEMBERS) {
    return false;
  }
  *core = s_members[i].name;
  *file_size = CORE_HEADER_SIZE + (unsigned)s_members[i].size;
  return true;
}

void tab5_overlay_report(void) {
  // one pass over the folder, names and sizes only (each file's header and
  // CRC are checked when its core loads)
  char dir[32], path[64], wrong[160] = "";
  core_dir(dir, sizeof dir);
  int ok = 0;
  for (int i = 0; i < N_MEMBERS; i++) {
    struct stat st;
    snprintf(path, sizeof path, "%s/%s.bin", dir, s_members[i].name);
    if (stat(path, &st) == 0 && (size_t)st.st_size == CORE_HEADER_SIZE + s_members[i].size) {
      ok++;
    } else if (strlen(wrong) + strlen(s_members[i].name) + 6 < sizeof wrong) {
      strcat(wrong, " ");
      strcat(wrong, s_members[i].name);
    }
  }
  if (ok == N_MEMBERS) {
    ESP_LOGI(TAG, "all %d core files in %s", N_MEMBERS, dir);
  } else {
    ESP_LOGW(TAG, "%d of %d core files in %s (missing or another size:%s): their games cannot start", ok, N_MEMBERS,
             dir, wrong);
  }
}

#endif
