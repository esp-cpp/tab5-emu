// See pc_keep.h
#include "pc_keep.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "diskundo.h"
#include "win_shell.h"

#define MOST_OLD (192u << 20)     // (bytes of <image>.old)
#define CHUNK (128u << 10)        // (written and read at once)
#define ROOM (256u << 10)         // (the devices' state: 100 KB)
#define HEAD 4096

typedef struct {
  uint32_t magic, format, id, config;
  uint32_t memory, devices; // bytes: after the head, at whole HEADs
  uint32_t memory_sum, devices_sum;
  uint8_t core[PGLUE_KEEP_BYTES];
  uint32_t sum;
} Head;
#define MAGIC 0x5045454b // "KEEP"
#define FORMAT 1

static struct {
  DiskUndo *undo;
  const char *image;
  int place; // (tiny386's disks[])
} disks[4];
static int disk_count;
static char ini[256];
static uint32_t config;
static PC *machine;
static uint8_t core_kept[PGLUE_KEEP_BYTES];
static int resumed;
static int shell_fd = -1;

static uint32_t sum(uint32_t h, const void *p, size_t bytes) { // (whole words)
  const uint32_t *w = p;
  for (size_t i = 0; i < bytes / 4; i++) {
    h = (h ^ w[i]) * 0x9e3779b1u;
    h ^= h >> 15;
  }
  return h;
}
static uint32_t text_sum(uint32_t h, const char *s) {
  for (; s && *s; s++) {
    h = (h ^ (uint8_t)*s) * 16777619u;
  }
  return h * 16777619u;
}
static uint32_t any_number(void) {
  const uint32_t from[2] = {psdk_uticks(), (uint32_t)time(NULL)};
  return sum(2166136261u, from, sizeof(from));
}

static void close_all(void) {
  for (int i = 0; i < disk_count; i++) {
    du_close(disks[i].undo);
  }
  disk_count = 0;
}

int keep_open(const PCConfig *conf, const char *ini_path, char *why, size_t why_size) {
  snprintf(ini, sizeof(ini), "%s", ini_path);
  resumed = 0;
  // (what must be the same for a kept PC to go on)
  const uint32_t numbers[] = {(uint32_t)conf->mem_size, (uint32_t)conf->vga_mem_size, (uint32_t)conf->cpu_gen, (uint32_t)conf->fpu};
  config = sum(2166136261u, numbers, sizeof(numbers));
  for (int i = 0; i < 4; i++) {
    struct stat st;
    config = text_sum(config, conf->disks[i]) + (uint32_t)conf->iscd[i];
    if (conf->disks[i] && stat(conf->disks[i], &st) == 0) {
      config = (config ^ (uint32_t)st.st_size) * 16777619u;
    }
  }
  for (int i = 0; i < 2; i++) {
    if (conf->fdd[i] && conf->fdd[i][0]) {
      return 0; // (floppies have no way back: the PC isn't kept)
    }
  }
  for (int i = 0; i < 4; i++) {
    if (!conf->disks[i] || !conf->disks[i][0] || conf->iscd[i]) {
      continue;
    }
    DiskUndo *undo = du_open(conf->disks[i], any_number(), MOST_OLD);
    if (!undo) {
      psdk_print(1, "PC: no way back for %s: the PC can't be kept", conf->disks[i]);
      close_all();
      return 0;
    }
    disks[disk_count].undo = undo;
    disks[disk_count].image = conf->disks[i];
    disks[disk_count++].place = i;
    if (du_half_way(undo)) {
      snprintf(why, why_size, "%s: it was being put back when the power went, and that can't be finished", conf->disks[i]);
      close_all();
      return -1;
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------
// the files
// ---------------------------------------------------------------------------

typedef struct {
  int fd;
  uint8_t *buf;
  size_t at, size; // (in buf; size: what it holds when read, may hold when written)
  uint32_t sum;
  size_t left;     // (to read into it)
  size_t bytes;    // written
} Stream;

static int all(int fd, void *p, size_t bytes, int wr) {
  for (uint8_t *b = p; bytes;) {
    const ssize_t k = wr ? write(fd, b, bytes) : read(fd, b, bytes);
    if (k <= 0) {
      return -1;
    }
    b += k;
    bytes -= (size_t)k;
  }
  return 0;
}
static int flush(Stream *s) {
  // (whole words for the sum, whole HEADs for the card)
  while (s->at % HEAD) {
    s->buf[s->at++] = 0;
  }
  s->sum = sum(s->sum, s->buf, s->at);
  s->bytes += s->at;
  const int r = all(s->fd, s->buf, s->at, 1);
  s->at = 0;
  return r;
}
static int to_stream(void *user, void *data, size_t bytes) {
  Stream *s = user;
  for (const uint8_t *p = data; bytes;) {
    const size_t k = bytes < s->size - s->at ? bytes : s->size - s->at;
    memcpy(s->buf + s->at, p, k);
    s->at += k;
    p += k;
    bytes -= k;
    if (s->at == s->size && flush(s)) {
      return -1;
    }
  }
  return 0;
}
static int from_stream(void *user, void *data, size_t bytes) {
  Stream *s = user;
  for (uint8_t *p = data; bytes;) {
    if (s->at == s->size) {
      s->size = s->left < CHUNK ? s->left : CHUNK;
      s->at = 0;
      if (!s->size || all(s->fd, s->buf, s->size, 0)) {
        s->size = 0;
        return -1;
      }
      s->left -= s->size;
      s->sum = sum(s->sum, s->buf, s->size);
    }
    const size_t k = bytes < s->size - s->at ? bytes : s->size - s->at;
    if (p) {
      memcpy(p, s->buf + s->at, k);
      p += k;
    }
    s->at += k;
    bytes -= k;
  }
  return 0;
}

static uint8_t *room(void **block) { // (at 128: whole cache lines, which the card's DMA can read itself)
  *block = malloc(ROOM + 127);
  return *block ? (uint8_t *)(((uintptr_t)*block + 127) & ~(uintptr_t)127) : NULL;
}

static void file_of(uint32_t id, char *path, size_t size) { snprintf(path, size, "%s.kept%u", ini, (unsigned)(id & 1)); }

static int keep_write(uint32_t id, const void *core) {
  char path[280];
  file_of(id, path, sizeof(path));
  void *block;
  Stream s = {.buf = room(&block), .size = CHUNK, .sum = 2166136261u};
  if (!s.buf) {
    return -1;
  }
  int bad = 1;
  s.fd = open(path, O_RDWR); // (an old one: its place on the card is used again)
  if (s.fd < 0) {
    s.fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0666);
  }
  if (s.fd >= 0) {
    Head h = {.magic = MAGIC, .format = FORMAT, .id = id, .config = config};
    memcpy(h.core, core, sizeof(h.core));
    memset(s.buf, 0, HEAD);
    Snapshot sn = {.mode = SNAP_SAVE, .io = to_stream, .user = &s};
    // (no head until all of it is there)
    bad = all(s.fd, s.buf, HEAD, 1) || fsync(s.fd) || pc_snapshot_memory(machine, &sn) || flush(&s);
    h.memory = s.bytes;
    h.memory_sum = s.sum;
    s.bytes = 0;
    s.sum = 2166136261u;
    s.size = ROOM;
    bad = bad || pc_snapshot(machine, &sn) || s.bytes || flush(&s) || fsync(s.fd);
    h.devices = s.bytes;
    h.devices_sum = s.sum;
    h.sum = sum(2166136261u, &h, offsetof(Head, sum));
    memset(s.buf, 0, HEAD);
    memcpy(s.buf, &h, sizeof(h));
    bad = bad || lseek(s.fd, 0, SEEK_SET) != 0 || all(s.fd, s.buf, HEAD, 1) || fsync(s.fd);
    close(s.fd);
    if (bad) {
      unlink(path);
    }
  }
  free(block);
  return bad ? -1 : 0;
}

// The memory from the file, and the devices' state looked at: 1: `then` may put it
// into the machine (a block to free), 0: nothing of use; the memory may be changed
static int keep_read(uint32_t id, Stream *s, void **block) {
  char path[280];
  file_of(id, path, sizeof(path));
  *block = NULL;
  *s = (Stream){.fd = open(path, O_RDONLY), .sum = 2166136261u};
  if (s->fd < 0) {
    return 0;
  }
  Head h;
  s->buf = room(block);
  int ok = s->buf && all(s->fd, s->buf, HEAD, 0) == 0;
  if (ok) {
    memcpy(&h, s->buf, sizeof(h));
    ok = h.magic == MAGIC && h.format == FORMAT && h.sum == sum(2166136261u, &h, offsetof(Head, sum)) && h.id == id &&
         h.config == config && h.devices <= ROOM;
  }
  if (ok) {
    s->left = h.memory;
    Snapshot sn = {.mode = SNAP_LOAD, .io = from_stream, .user = s};
    ok = pc_snapshot_memory(machine, &sn) == 0 && s->left == 0 && s->sum == h.memory_sum;
  }
  if (ok) {
    ok = all(s->fd, s->buf, h.devices, 0) == 0 && sum(2166136261u, s->buf, h.devices) == h.devices_sum;
    s->at = 0;
    s->size = h.devices;
  }
  close(s->fd);
  if (ok) {
    Snapshot sn = {.mode = SNAP_CHECK, .io = from_stream, .user = s};
    ok = pc_snapshot(machine, &sn) == 0;
    s->at = 0;
    memcpy(core_kept, h.core, sizeof(core_kept));
  }
  if (!ok) {
    free(*block);
  }
  return ok;
}

// ---------------------------------------------------------------------------
// a session's begin and end
// ---------------------------------------------------------------------------

// the disks' common point: its number, 0 if they have none
static uint32_t common(int point) {
  uint32_t id = disk_count ? du_point(disks[0].undo, point) : 0;
  for (int i = 1; i < disk_count; i++) {
    if (du_point(disks[i].undo, point) != id) {
      id = 0;
    }
  }
  return id;
}
static uint32_t pieces(int point) {
  uint32_t n = 0;
  for (int i = 0; i < disk_count; i++) {
    n += du_pieces(disks[i].undo, point);
  }
  return n;
}
static int go_back(int point, char *why, size_t why_size) {
  const uint32_t n = pieces(point), t0 = psdk_uticks();
  for (int i = 0; i < disk_count; i++) {
    if (du_go_back(disks[i].undo, point)) {
      if (i > 0 || du_half_way(disks[i].undo)) {
        snprintf(why, why_size, "%s can't be put back to what it was", disks[i].image);
        return -1;
      }
      return 0;
    }
    // (a change of its shell that was cut off is undone by this too)
    char path[280];
    snprintf(path, sizeof(path), "%s.undo", disks[i].image);
    unlink(path);
  }
  psdk_print(0, "PC: its disk is as it was: %u pieces put back, %u ms", (unsigned)n, (unsigned)((psdk_uticks() - t0) / 1000));
  return 1;
}

int keep_start(PC *pc, const PglueStart *how, char *why, size_t why_size) {
  machine = pc;
  if (!disk_count) {
    return 0;
  }
  int cut_off = 0, changed = 0;
  for (int i = 0; i < disk_count; i++) {
    cut_off |= !du_was_closed(disks[i].undo);
  }
  if (cut_off) {
    psdk_print(0, "PC: the last session was cut off");
  }
  const int back = cut_off && how->go_back;
  for (int point = DU_NEWEST; how->resume && point <= DU_OLDER; point++) {
    const uint32_t id = common(point), t0 = psdk_uticks();
    if (!id) {
      continue;
    }
    if (point == DU_NEWEST && pieces(point) && !back) {
      break; // (its disks went on since: that is newer)
    }
    Stream s;
    void *block;
    changed = 1;
    if (!keep_read(id, &s, &block)) {
      psdk_print(1, "PC: the PC kept %s can't be read", point == DU_NEWEST ? "last" : "before");
      continue;
    }
    int r = pieces(point) || point == DU_OLDER ? go_back(point, why, why_size) : 1;
    if (r == 1) {
      Snapshot sn = {.mode = SNAP_LOAD, .io = from_stream, .user = &s};
      resumed = pc_snapshot(machine, &sn) == 0;
      if (!resumed) { // (looked at before: no memory for it)
        snprintf(why, why_size, "no memory for the PC as it was kept");
        r = -1;
      }
    }
    free(block);
    if (r < 0) {
      return -1;
    }
    if (resumed) {
      psdk_print(0, "PC: it goes on where it was, %u ms", (unsigned)((psdk_uticks() - t0) / 1000));
      return 1;
    }
  }
  if (changed) { // (the memory as pc_new() makes it)
    memset(pc->phys_mem, 0, 0xa0000);
    memset(pc->phys_mem + 0xc0000, 0, (size_t)pc->phys_mem_size - 0xc0000);
    memset(pc->vga_mem, 0, (size_t)pc->vga_mem_size);
  }
  if (back && common(DU_SHUTDOWN) && pieces(DU_SHUTDOWN) && go_back(DU_SHUTDOWN, why, why_size) < 0) {
    return -1;
  }
  for (int i = 0; i < disk_count; i++) {
    du_drop_snapshots(disks[i].undo);
  }
  return 0;
}

static int read_first(void *user, uint64_t sector, uint8_t *buf, int n) {
  return lseek(shell_fd, (off_t)sector * 512, SEEK_SET) < 0 || all(shell_fd, buf, (size_t)n * 512, 0) ? -1 : 0;
}
static void first_written(uint32_t sector, uint32_t count) { du_before_write(disks[0].undo, sector, (int)count); }

void keep_changing(void) {
  if (disk_count && disks[0].place == 0 && (shell_fd = open(disks[0].image, O_RDONLY)) >= 0) {
    du_reader(disks[0].undo, read_first, NULL);
    du_syncing(disks[0].undo);
    win_shell_before_write = first_written;
  }
}
void keep_changed(void) {
  if (shell_fd >= 0) {
    win_shell_before_write = NULL;
    du_synced(disks[0].undo);
    du_reader(disks[0].undo, NULL, NULL);
    close(shell_fd);
    shell_fd = -1;
  }
}

void keep_attach(void) {
  for (int i = 0; i < disk_count; i++) {
    if (ide_set_undo(disks[i].place < 2 ? machine->ide : machine->ide2, disks[i].place & 1, disks[i].undo)) {
      psdk_print(1, "PC: no way back for %s: the PC can't be kept", disks[i].image);
      for (int k = 0; k < i; k++) {
        ide_set_undo(disks[k].place < 2 ? machine->ide : machine->ide2, disks[k].place & 1, NULL);
      }
      for (int k = 0; k < disk_count; k++) {
        du_shut_down(disks[k].undo); // (its time tells the next session that it changed since)
      }
      close_all();
      return;
    }
  }
}

const void *keep_core(void) { return resumed ? core_kept : NULL; }

int keep_end(PglueEnd how, const void *core) {
  int result = how == PGLUE_KEEP ? -1 : 0;
  if (disk_count && machine) {
    int synced = 1;
    for (int i = 0; i < disk_count; i++) {
      du_syncing(disks[i].undo);
      synced &= ide_sync(disks[i].place < 2 ? machine->ide : machine->ide2, disks[i].place & 1) == 0;
      du_synced(disks[i].undo);
    }
    if (how == PGLUE_SHUT_DOWN && synced) {
      for (int i = 0; i < disk_count; i++) {
        du_shut_down(disks[i].undo);
      }
    } else if (how == PGLUE_KEEP && synced) {
      // (in the file that doesn't have the newest one: that stays good until this one is)
      const uint32_t t0 = psdk_uticks(), id = (any_number() & ~1u) | (~du_point(disks[0].undo, DU_NEWEST) & 1);
      if (id && keep_write(id, core) == 0) {
        for (int i = 0; i < disk_count; i++) {
          du_snapshot(disks[i].undo, id);
        }
        result = common(DU_NEWEST) == id ? 0 : -1;
      }
      psdk_print(result != 0, "PC: %s, %u ms", result ? "it can't be kept" : "kept as it is", (unsigned)((psdk_uticks() - t0) / 1000));
    }
  }
  close_all();
  machine = NULL;
  return result;
}

void keep_leave(void) {
  keep_changed();
  for (int i = 0; i < disk_count; i++) {
    du_leave(disks[i].undo);
  }
  disk_count = 0;
  machine = NULL;
}
