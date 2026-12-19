// The PC core's platform layer (C: tiny386's headers are C): the machine
// (tiny386's pc.c) built from an ini file, the memory, time and ROM loading
// tiny386 asks its platform for, and the calls pc_core.cpp makes (pc_sdk.h).
// In place of tiny386's esp/main/esp_main.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pc.h"

#include "pc_sdk.h"

static PC *glue_pc;
static uint16_t *glue_fb;
static char glue_error[256];
static char glue_dir[256]; // (the ini's folder: its relative paths are in it)
static volatile int glue_drawn;

// ---------------------------------------------------------------------------
// what tiny386 asks of its platform (pc.h's HAL, BUILD_ESP32's extras)
// ---------------------------------------------------------------------------

uint32_t get_uticks(void) { return psdk_uticks(); }

// The guest's RAM and VGA RAM: the core's scratch block, from its start
static uint8_t *glue_memory;
static size_t glue_memory_size, glue_memory_used;

void *bigmalloc(size_t size) {
  size = (size + 4095) & ~(size_t)4095;
  if (glue_memory_used + size <= glue_memory_size) {
    void *p = glue_memory + glue_memory_used;
    glue_memory_used += size;
    return p;
  }
  return psdk_malloc(size); // (pglue_init() made sure the RAM fits: this is the rest)
}

// Small things (devices' states, the disks') in the guest's RAM where the
// guest has none, 0xa0020-0xc0000 (pc.c's pcmalloc_init(), as on an ESP32);
// the heap when it is full
static char *glue_hole;
static long glue_hole_used, glue_hole_size;

void pcmalloc_init(void *ptr, long len) {
  glue_hole = ptr;
  glue_hole_size = len;
  glue_hole_used = 0;
}

void *pcmalloc(long size) {
  size = (size + 31) / 32 * 32;
  if (glue_hole && glue_hole_used + size <= glue_hole_size) {
    void *p = glue_hole + glue_hole_used;
    glue_hole_used += size;
    return p;
  }
  return psdk_calloc(1, (size_t)size);
}

int load_rom(void *phys_mem, const char *file, uword addr, int backward) {
  FILE *f = fopen(file, "rb");
  if (!f) {
    psdk_print(1, "PC: no %s", file);
    return 0;
  }
  fseek(f, 0, SEEK_END);
  const long len = ftell(f);
  rewind(f);
  if (len <= 0 || (long)addr < len) {
    fclose(f);
    return 0;
  }
  fread((char *)phys_mem + (backward ? addr - len : addr), 1, (size_t)len, f);
  fclose(f);
  return (int)len;
}

// (BUILD_ESP32's: the ESP32 port's SD card as a disk, and its network)
void *rawsd;
void (*_Atomic esp32_send_packet)(uint8_t *buf, int size);

// ---------------------------------------------------------------------------
// the machine
// ---------------------------------------------------------------------------

const char *pglue_error(void) { return glue_error; }

static void glue_redraw(void *opaque, int x, int y, int w, int h) {
  (void)opaque;
  (void)x;
  (void)y;
  (void)w;
  (void)h;
  glue_drawn = 1;
}

// the ini's keys with a file, relative to the ini's folder
static int glue_ini(void *user, const char *section, const char *name, const char *value) {
  static const char *const files[] = {"bios", "vga_bios", "hda", "hdb", "hdc", "hdd", "cda", "cdb",
                                      "cdc", "cdd", "fda", "fdb", "linuxstart", "kernel", "initrd"};
  char full[512];
  if (!strcmp(section, "pc") && value[0] && value[0] != '/') {
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
      if (!strcmp(name, files[i])) {
        snprintf(full, sizeof(full), "%s/%s", glue_dir, value);
        value = full;
        break;
      }
    }
  }
  return parse_conf_ini(user, section, name, value);
}

static int glue_file_missing(const char *path, const char *mode, const char *what) {
  FILE *f = fopen(path, mode);
  if (!f) {
    snprintf(glue_error, sizeof(glue_error), "can't open the %s %s", what, path);
    return 1;
  }
  fclose(f);
  return 0;
}

int pglue_init(const char *ini_path, void *memory, size_t bytes, int *width, int *height) {
  static PCConfig conf; // (its strings stay: the machine keeps them)
  memset(&conf, 0, sizeof(conf));
  glue_error[0] = 0;
  // (defaults for Windows 95 and its games: a 586 with its FPU, 16 MB)
  conf.mem_size = 16 * 1024 * 1024;
  conf.vga_mem_size = 1024 * 1024; // (800x600 in 16-bit colour, 1024x768 in 256)
  conf.cpu_gen = 5;
  conf.fpu = 1;
  conf.fill_cmos = 1;
  conf.width = 800;
  conf.height = 600;

  snprintf(glue_dir, sizeof(glue_dir), "%s", ini_path);
  char *slash = strrchr(glue_dir, '/');
  if (slash) {
    *slash = 0;
  } else {
    strcpy(glue_dir, ".");
  }
  const int line = ini_parse(ini_path, glue_ini, &conf);
  if (line) {
    snprintf(glue_error, sizeof(glue_error), line < 0 ? "can't read %s" : "%s: an error on line %d", ini_path,
             line);
    return -1;
  }
  if (!conf.bios || !conf.vga_bios) {
    snprintf(glue_error, sizeof(glue_error), "%s needs bios = and vga_bios = (SeaBIOS's bios.bin, vgabios.bin)",
             ini_path);
    return -1;
  }
  if (glue_file_missing(conf.bios, "rb", "BIOS") || glue_file_missing(conf.vga_bios, "rb", "VGA BIOS")) {
    return -1;
  }
  for (int i = 0; i < 4; i++) {
    if (conf.disks[i] && conf.disks[i][0] &&
        glue_file_missing(conf.disks[i], conf.iscd[i] ? "rb" : "r+b", conf.iscd[i] ? "CD image" : "disk image")) {
      return -1;
    }
  }
  for (int i = 0; i < 2; i++) {
    if (conf.fdd[i] && conf.fdd[i][0] && glue_file_missing(conf.fdd[i], "rb", "floppy image")) {
      return -1;
    }
  }
  if (conf.width > *width || conf.height > *height || conf.width < 640 || conf.height < 400) {
    snprintf(glue_error, sizeof(glue_error), "[display] %dx%d: from 640x400 to %dx%d", conf.width, conf.height,
             *width, *height);
    return -1;
  }
  // (the RAM, the VGA's and the frame buffer all in the scratch block: the
  // firmware has little PSRAM besides)
  const size_t fb_bytes = ((size_t)conf.width * conf.height * 2 + 4095) & ~(size_t)4095;
  if ((size_t)conf.mem_size + (size_t)conf.vga_mem_size + fb_bytes > bytes) {
    snprintf(glue_error, sizeof(glue_error),
             "mem_size %ldK, vga_mem_size %ldK and the %dx%d screen's %uK: at most %uK together", conf.mem_size >> 10,
             conf.vga_mem_size >> 10, conf.width, conf.height, (unsigned)(fb_bytes >> 10), (unsigned)(bytes >> 10));
    return -1;
  }
  glue_memory = memory;
  glue_memory_size = bytes;
  glue_memory_used = 0;

  uint16_t *fb = bigmalloc(fb_bytes);
  memset(fb, 0, fb_bytes);
  glue_pc = pc_new(glue_redraw, NULL, (u8 *)fb, &conf);
  glue_pc->full_update = 1;
  glue_fb = fb;
  load_bios_and_reset(glue_pc);
  glue_pc->boot_start_time = get_uticks();
  *width = conf.width;
  *height = conf.height;
  psdk_print(0, "PC: %ld KB, VGA %ld KB, a %s86%s, %dx%d; %s", conf.mem_size >> 10, conf.vga_mem_size >> 10,
             conf.cpu_gen == 3 ? "3" : conf.cpu_gen == 4 ? "4" : conf.cpu_gen == 5 ? "5" : "6",
             conf.fpu ? " with its FPU" : "", conf.width, conf.height, ini_path);
  return 0;
}

uint16_t *pglue_frame_buffer(void) { return glue_fb; }

void pglue_step(void) { pc_step(glue_pc); }

void pglue_reset(void) { glue_pc->reset_request = 1; }

int pglue_vga_step(void) {
  glue_drawn = 0;
  pc_vga_step(glue_pc);
  return glue_drawn;
}

void pglue_audio(int16_t *stereo, int frames) {
  memset(stereo, 0, (size_t)frames * 4);
  mixer_callback(glue_pc, (uint8_t *)stereo, frames * 4);
}

void pglue_key(int keycode, int down) { ps2_put_keycode(glue_pc->kbd, down, keycode); }

void pglue_mouse(int dx, int dy, int dz, int buttons) { ps2_mouse_event(glue_pc->mouse, dx, dy, dz, buttons); }

long pglue_instructions(void) { return cpui386_get_cycle(glue_pc->cpu); }

int pglue_powered_off(void) { return glue_pc->shutdown_state == 8; }
