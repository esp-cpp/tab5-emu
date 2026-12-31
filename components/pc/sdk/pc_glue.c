// The PC core's platform layer (C: tiny386's headers are C): the machine
// (tiny386's pc.c) built from an ini file, the memory, time and ROM loading
// tiny386 asks its platform for, and the calls pc_core.cpp makes (pc_sdk.h).
// In place of tiny386's esp/main/esp_main.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pc.h"

#include "pc_keep.h"
#include "pc_sdk.h"
#include "win_shell.h"

static PC *glue_pc;
static uint16_t *glue_fb; // (the frame buffer the VGA draws into: glue_width x glue_height)
static int glue_width, glue_height;
static char glue_error[256];
static char glue_dir[256]; // (the ini's folder: its relative paths are in it)
static char glue_program[256]; // ([start] program)
static int glue_no_desktop;    // (it runs in place of Windows' desktop)
static volatile int glue_drawn;

// ---------------------------------------------------------------------------
// what tiny386 asks of its platform (pc.h's HAL, BUILD_ESP32's extras)
// ---------------------------------------------------------------------------

// (the guest's: a PC that goes on where it was has the time it had then)
static uint32_t glue_ahead_us;
uint32_t get_uticks(void) { return psdk_uticks() + glue_ahead_us; }
void set_uticks(uint32_t now) { glue_ahead_us = now - psdk_uticks(); }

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

void *pglue_scratch_take(size_t bytes) {
  const size_t reserve = 256 << 10; // (for bigmalloc()s after this)
  const size_t start = (glue_memory_used + 63) & ~(size_t)63;
  if (!glue_memory || start + bytes + reserve > glue_memory_size) {
    return NULL;
  }
  glue_memory_used = start + bytes;
  return glue_memory + start;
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
  if (!strcmp(section, "start")) { // (ours, not tiny386's)
    if (!strcmp(name, "program")) {
      snprintf(glue_program, sizeof(glue_program), "%s", value);
    }
    return 1;
  }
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

void fast_pd_set_size(size_t bytes); // (tiny386's fast/fast_pd.h)

// The ini's program in place of Windows' desktop, or the desktop again (another
// ini may have the same disk). false: the disk isn't fit to start from
static int glue_set_program(const char *disk, int start_program) {
  char why[200];
  const char *program = start_program && glue_program[0] ? glue_program : NULL;
  int done = win_shell(disk, program, why, sizeof(why));
  if (done < 0 && program) {
    psdk_print(1, "PC: %s: not in place of the desktop: %s", program, why);
    program = NULL;
    done = win_shell(disk, NULL, why, sizeof(why));
  }
  if (done == -2) {
    snprintf(glue_error, sizeof(glue_error), "%s: %s", disk, why);
    return 0;
  }
  if (done < 0) {
    psdk_print(1, "PC: %s: its shell stays as it is: %s", disk, why);
  } else if (done > 0) {
    psdk_print(0, "PC: Windows starts %s", program ? program : "its desktop");
  }
  glue_no_desktop = done >= 0 && program;
  return 1;
}

static int glue_start(const char *ini_path, const PglueStart *how, void *memory, size_t bytes, int *width, int *height) {
  static PCConfig conf; // (its strings stay: the machine keeps them)
  memset(&conf, 0, sizeof(conf));
  glue_error[0] = 0;
  glue_program[0] = 0;
  glue_no_desktop = 0;
  // (defaults for Windows 95 and its games: a 586 with its FPU, 12 MB; with
  // the pre-decoder's tables in the scratch block too, see below)
  conf.mem_size = 12 * 1024 * 1024;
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
  // (the fast path's pre-decoded blocks and their tables, fast_pd.h's pd_init:
  // without the room, no blocks and no recompiler, at a third of the speed)
  const size_t pd_bytes = FAST_PD_SIZE + (size_t)conf.mem_size / 128 * 4 + (size_t)conf.mem_size / 4096 * 4 + 8192 * 4 +
                          4 * 4096;
  if ((size_t)conf.mem_size + (size_t)conf.vga_mem_size + fb_bytes + pd_bytes > bytes) {
    psdk_print(1, "PC: mem_size %ldK leaves no room for the fast path's blocks (%uK): it runs slower",
               conf.mem_size >> 10, (unsigned)(pd_bytes >> 10));
  } else {
    // (the blocks get what's left, but the recompiler's code and pglue_scratch_take()'s reserve: less RAM
    // for the guest, more blocks)
    const size_t rest = bytes - (size_t)conf.mem_size - (size_t)conf.vga_mem_size - fb_bytes - pd_bytes;
    const size_t keep = JIT_CODE_SIZE + (256 << 10) + (64 << 10);
    if (rest > keep) {
      fast_pd_set_size(FAST_PD_SIZE + rest - keep);
      psdk_print(0, "PC: %u KB for the fast path's blocks", (unsigned)((FAST_PD_SIZE + rest - keep) >> 10));
    }
  }
  if ((size_t)conf.mem_size + (size_t)conf.vga_mem_size + fb_bytes > bytes) {
    snprintf(glue_error, sizeof(glue_error),
             "mem_size %ldK, vga_mem_size %ldK and the %dx%d screen's %uK: at most %uK together", conf.mem_size >> 10,
             conf.vga_mem_size >> 10, conf.width, conf.height, (unsigned)(fb_bytes >> 10), (unsigned)(bytes >> 10));
    return -2;
  }
  if (keep_open(&conf, ini_path, glue_error, sizeof(glue_error))) {
    return -1;
  }
  glue_memory = memory;
  glue_memory_size = bytes;
  glue_memory_used = 0;

  uint16_t *fb = bigmalloc(fb_bytes);
  memset(fb, 0, fb_bytes);
  glue_pc = pc_new(glue_redraw, NULL, (u8 *)fb, &conf);
  glue_fb = fb;
  glue_width = conf.width;
  glue_height = conf.height;
  const int goes_on = keep_start(glue_pc, how, glue_error, sizeof(glue_error));
  if (goes_on < 0) {
    return -1;
  }
  if (!goes_on) {
    if (conf.disks[0] && conf.disks[0][0] && !conf.iscd[0]) {
      keep_changing();
      const int fit = glue_set_program(conf.disks[0], how->start_program);
      keep_changed();
      if (!fit) {
        return -1;
      }
    } else if (glue_program[0]) {
      psdk_print(1, "PC: %s: not in place of the desktop: hda is no disk", glue_program);
    }
    load_bios_and_reset(glue_pc);
    glue_pc->boot_start_time = get_uticks();
  }
  if (keep_attach(glue_error, sizeof(glue_error))) {
    return -1;
  }
  *width = conf.width;
  *height = conf.height;
  psdk_print(0, "PC: %ld KB, VGA %ld KB, a %s86%s, %dx%d; %s", conf.mem_size >> 10, conf.vga_mem_size >> 10,
             conf.cpu_gen == 3 ? "3" : conf.cpu_gen == 4 ? "4" : conf.cpu_gen == 5 ? "5" : "6",
             conf.fpu ? " with its FPU" : "", conf.width, conf.height, ini_path);
  return 0;
}

int pglue_init(const char *ini_path, const PglueStart *how, void *memory, size_t bytes, int *width, int *height) {
  const int r = glue_start(ini_path, how, memory, bytes, width, height);
  if (r) {
    keep_leave();
  }
  return r;
}

const void *pglue_resumed(void) { return keep_core(); }
int pglue_can_keep(void) { return keep_possible(); }
int pglue_end(PglueEnd how, const void *keep) {
  if (how == PGLUE_NOT_RUN) {
    keep_leave();
    return 0;
  }
  return keep_end(how, keep);
}

static volatile int glue_waited; // (the guest halted since the last frame: it has time)

// the time the CPU was halted, from one step without an instruction to the next
static uint32_t glue_idle_us, glue_idle_since;
static int glue_idle;
void pglue_step(void) {
  const long before = cpui386_get_cycle(glue_pc->cpu);
  pc_step(glue_pc);
  if (cpui386_get_cycle(glue_pc->cpu) == before) {
    glue_waited = 1;
    const uint32_t now = get_uticks();
    if (glue_idle) {
      glue_idle_us += now - glue_idle_since;
    }
    glue_idle = 1;
    glue_idle_since = now;
  } else {
    glue_idle = 0;
  }
}
uint32_t pglue_idle_us(void) { return glue_idle_us; }
int pglue_real_mode(void) {
  CPUI386_State state;
  cpui386_get_state(glue_pc->cpu, &state);
  return !(state.cr0 & 1);
}
int pglue_paging(void) {
  CPUI386_State state;
  cpui386_get_state(glue_pc->cpu, &state);
  return (state.cr0 >> 31) & 1;
}
int pglue_no_desktop(void) { return glue_no_desktop; }
void pglue_set_no_desktop(int on) { glue_no_desktop = on; }

void pglue_reset(void) { glue_pc->reset_request = 1; }

// pc_vga_step(), but the VGA draws a frame only when something may have
// changed it (pc->vga_dirty: a write to its memory or registers), and every
// 200 ms anyway (the text cursor's blink): showing a frame takes memory
// bandwidth the CPU would have (a third of its speed at 60 frames a second)
static uint32_t glue_last_frame_us;
// the picture pglue_vga_step() drew last: the guest's alone (its mode's size), not the frame buffer around it
static PgluePicture glue_pic;
static volatile uint32_t glue_busy_us = 1000000 / 15;
static volatile uint32_t glue_button_us; // when a mouse button went down or up last (0: never)
#define GLUE_PLAYING_US 5000000
void fast_lfb_rearm(void); // (tiny386's fast/fast.h)

int pglue_vga_step(void) {
  if (!vga_step(glue_pc->vga)) {
    return 0; // (not at the retrace)
  }
  const uint32_t now = get_uticks(), since = now - glue_last_frame_us;
  if (!glue_pc->vga_dirty && since < 200000) {
    return 0;
  }
  // (the display's part of the memory and its caches is the guest's loss: Golf, 640x480 in 256 colours, was 1 %
  // slower with 10 frames a second, 6 % with 15, 8 % with 30. But for some seconds after a button it is 30: what then
  // moves is watched, and timed by hand, such as Golf's swing, whose golfer has some 20 poses a second)
  const int playing = glue_button_us && now - glue_button_us < GLUE_PLAYING_US;
  if (glue_pic.w * glue_pic.h >= 640 * 480 && since < (glue_waited || playing ? 33000 : glue_busy_us)) {
    return 0;
  }
  glue_waited = 0;
  glue_pc->vga_dirty = 0; // (a write from now on: the next retrace's frame)
  fast_lfb_rearm();       // (the frame buffer's writes go straight to it: the next one after this marks it)
  glue_drawn = 0;
  VGAPicture direct;
  if (vga_direct(glue_pc->vga, &direct)) {
    glue_pic = (PgluePicture){direct.pixels, direct.palette, direct.w, direct.h, direct.pitch};
    glue_drawn = 1;
  } else {
    int x, y, w, h;
    vga_refresh(glue_pc->vga, glue_pc->redraw, glue_pc->redraw_data, glue_pc->full_update != 0);
    vga_picture(glue_pc->vga, &x, &y, &w, &h);
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > glue_width || y + h > glue_height) {
      x = y = 0;
      w = glue_width;
      h = glue_height;
    }
    glue_pic = (PgluePicture){glue_fb + y * glue_width + x, NULL, w, h, glue_width};
  }
  if (glue_pc->full_update == 2) {
    glue_pc->full_update = 0;
  }
  glue_last_frame_us = now;
  return glue_drawn;
}

void pglue_picture(PgluePicture *p) { *p = glue_pic; }

extern const uint8_t vgafont16[256 * 16];
void pglue_picture_with(const char *text, PgluePicture *p) {
  const PgluePicture was = glue_pic;
  const int w = was.w < glue_width ? was.w : glue_width, h = was.h < glue_height ? was.h : glue_height;
  if (!was.pixels || w < 320 || h < 200) {
    *p = was;
    return;
  }
  // (into the frame buffer from its start; it may be in there itself, further on, with its pitch: line by line, forward)
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const size_t i = (size_t)y * was.pitch + x;
      const uint16_t c = was.palette ? was.palette[((const uint8_t *)was.pixels)[i]] : ((const uint16_t *)was.pixels)[i];
      glue_fb[(size_t)y * w + x] = c >> 1 & 0x7bef;
    }
  }
  const int twice = w >= 640 ? 2 : 1, length = (int)strlen(text), x0 = (w - length * 8 * twice) / 2, y0 = (h - 16 * twice) / 2;
  for (int y = 0; y < 16 * twice; y++) {
    for (int x = 0; x < length * 8 * twice; x++) {
      const int on = vgafont16[(uint8_t)text[x / 8 / twice] * 16 + y / twice] >> (7 - x / twice % 8) & 1;
      if (on && x0 + x >= 0 && x0 + x < w) {
        glue_fb[(size_t)(y0 + y) * w + x0 + x] = 0xffff;
      }
    }
  }
  *p = (PgluePicture){glue_fb, NULL, w, h, w};
}

void pglue_busy_frames(int per_second) { glue_busy_us = 1000000 / per_second; }

void pglue_audio(int16_t *stereo, int frames) {
  memset(stereo, 0, (size_t)frames * 4);
  mixer_callback(glue_pc, (uint8_t *)stereo, frames * 4);
}

void pglue_key(int keycode, int down) { ps2_put_keycode(glue_pc->kbd, down, keycode); }

void pglue_mouse(int dx, int dy, int dz, int buttons) {
  static int last;
  if (buttons != last) {
    last = buttons;
    glue_button_us = get_uticks() | 1;
  }
  ps2_mouse_event(glue_pc->mouse, dx, dy, dz, buttons);
}

long pglue_instructions(void) { return cpui386_get_cycle(glue_pc->cpu); }

int pglue_powered_off(void) { return glue_pc->shutdown_state == 8; }
