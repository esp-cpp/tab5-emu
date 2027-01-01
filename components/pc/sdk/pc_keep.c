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
#ifdef DU_TEST
#include "undotest.h" // (test/keeptest.c's files, on which the power goes)
extern uint32_t test_most_old;
#define MOST_OLD test_most_old
#else
#define MOST_OLD (192u << 20)     // (bytes of <image>.old)
#endif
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
static int floppies; // (they have no way back: the PC isn't kept)
static const PCConfig *pc_conf;
static char ini[256];
static uint32_t config;
static uint32_t my_tag; // (this ini's, not 0: whose the kept machine of a point is, and who went back to the last shutdown)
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

static int is_disk(int i) { return pc_conf->disks[i] && pc_conf->disks[i][0] && !pc_conf->iscd[i]; }

static void close_all(void) {
  for (int i = 0; i < disk_count; i++) {
    du_close(disks[i].undo);
  }
  disk_count = 0;
}

static const char kHalfWay[] = "%s was being put back, and that can't be finished. Is the card full? Or was the image "
                               "replaced or changed since? (Then delete its .old file)";

// A session without a record: what the disks' files say isn't true any more once their images are written. 0, or -1: that
// can't be said in them
static int no_record(char *why, size_t why_size) {
  for (int i = 0; i < disk_count; i++) {
    du_leave(disks[i].undo);
  }
  disk_count = 0;
  for (int i = 0; i < 4; i++) {
    const int r = is_disk(i) ? du_forget(pc_conf->disks[i]) : 0;
    if (r) {
      snprintf(why, why_size, r > 0 ? kHalfWay : "%s.old can't be written: is the card full, or write-protected?", pc_conf->disks[i]);
      return -1;
    }
  }
  psdk_print(1, "PC: no record of what is written to its disk: the PC can't be kept");
  return 0;
}

int keep_open(const PCConfig *conf, const char *ini_path, char *why, size_t why_size) {
  snprintf(ini, sizeof(ini), "%s", ini_path);
  resumed = 0;
  pc_conf = conf;
  my_tag = text_sum(2166136261u, ini_path) | 1;
  floppies = (conf->fdd[0] && conf->fdd[0][0]) || (conf->fdd[1] && conf->fdd[1][0]);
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
  const uint32_t this_start = any_number();
  for (int i = 0; i < 4; i++) {
    if (!is_disk(i)) {
      continue;
    }
    DiskUndo *undo = du_open(conf->disks[i], this_start, MOST_OLD);
    if (!undo) {
      return no_record(why, why_size);
    }
    disks[disk_count].undo = undo;
    disks[disk_count].image = conf->disks[i];
    disks[disk_count++].place = i;
    if (du_half_way(undo)) {
      snprintf(why, why_size, kHalfWay, conf->disks[i]);
      keep_leave();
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

// The memory from the file, and the devices' state looked at. FINE: it can go into the machine (a block to free); else
// the memory may be changed. NONE: there's no such file any more, or it is another PC's (its ini was changed) or another
// version's; DAMAGED: it was written whole (its point says so), and isn't now
enum { FINE, NONE, DAMAGED };
static int keep_read(uint32_t id, Stream *s, void **block) {
  char path[280];
  file_of(id, path, sizeof(path));
  *block = NULL;
  *s = (Stream){.fd = open(path, O_RDONLY), .sum = 2166136261u};
  if (s->fd < 0) {
    return NONE;
  }
  Head h;
  int result = DAMAGED;
  s->buf = room(block);
  if (s->buf && all(s->fd, s->buf, HEAD, 0) == 0) {
    memcpy(&h, s->buf, sizeof(h));
    if (h.magic == MAGIC && h.format == FORMAT && h.sum == sum(2166136261u, &h, offsetof(Head, sum))) {
      if (h.id != id || h.config != config || h.devices > ROOM) {
        result = NONE;
      } else {
        s->left = h.memory;
        Snapshot sn = {.mode = SNAP_LOAD, .io = from_stream, .user = s};
        if (pc_snapshot_memory(machine, &sn) == 0 && s->left == 0 && s->sum == h.memory_sum &&
            all(s->fd, s->buf, h.devices, 0) == 0 && sum(2166136261u, s->buf, h.devices) == h.devices_sum) {
          // (all of it is as it was written: would the machine take it?)
          s->at = 0;
          s->size = h.devices;
          sn = (Snapshot){.mode = SNAP_CHECK, .io = from_stream, .user = s};
          result = pc_snapshot(machine, &sn) == 0 ? FINE : NONE;
          s->at = 0;
          memcpy(core_kept, h.core, sizeof(core_kept));
        }
      }
    }
  }
  close(s->fd);
  if (result != FINE) {
    free(*block);
  }
  return result;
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
// All disks to the point, or each to its last session's end: 1; 0: nothing was changed; -1: some are, or half (why)
#define LAST_END -1
static int go_back(int point, char *why, size_t why_size) {
  const uint32_t t0 = psdk_uticks();
  uint32_t n = 0;
  int changed = 0, to = point;
  if (point == LAST_END) {
    to = DU_SHUTDOWN;
    for (int i = 0; i < disk_count; i++) {
      to = du_point(disks[i].undo, DU_NEWEST) ? DU_NEWEST : to;
    }
  }
  // (all disks to the same moment, or none of them: one that went back alone doesn't fit the others)
  if (!common(to)) {
    psdk_print(1, "PC: its disk can't go back: too much was written since");
    return 0;
  }
  for (int i = 0; i < disk_count && disk_count > 1; i++) {
    if (!du_can_go_back(disks[i].undo, to)) {
      psdk_print(1, "PC: %s can't go back: a piece of what it had is damaged", disks[i].image);
      return 0;
    }
  }
  for (int i = 0; i < disk_count; i++) {
    if (!du_pieces(disks[i].undo, to) && to == DU_NEWEST) {
      continue;
    }
    // (win_shell.c's change that was cut off, if there is one, is undone by this: its own undo would come too late)
    char path[280];
    snprintf(path, sizeof(path), "%s.undo", disks[i].image);
    unlink(path);
    n += du_pieces(disks[i].undo, to);
    if (du_go_back(disks[i].undo, to)) {
      if (changed || du_half_way(disks[i].undo)) {
        snprintf(why, why_size, "%s can't be put back to what it was", disks[i].image);
        return -1;
      }
      psdk_print(1, "PC: its disk can't go back: a piece of what it had is damaged");
      return 0;
    }
    changed = 1;
  }
  psdk_print(0, "PC: its disk is as it was: %u pieces put back, %u ms", (unsigned)n, (unsigned)((psdk_uticks() - t0) / 1000));
  return 1;
}

// The machine from the point's file: 1; 0: it isn't there or damaged (*damaged)
static int go_on(int point, int *damaged, char *why, size_t why_size) {
  const uint32_t id = common(point), t0 = psdk_uticks();
  Stream s;
  void *block;
  *damaged = 0;
  if (!id || du_tag(disks[0].undo, point) != my_tag) { // (no machine was kept then, or another ini's)
    return 0;
  }
  int r = keep_read(id, &s, &block);
  if (r == DAMAGED) { // (once more: it may have been the card)
    r = keep_read(id, &s, &block);
  }
  if (r != FINE) {
    psdk_print(r == DAMAGED, "PC: it can't go on where it was %s: %s", point == DU_NEWEST ? "last" : "before",
               r == DAMAGED ? "the file is damaged" : "there's no file for that");
    *damaged = r == DAMAGED;
    return 0;
  }
  // (the older one becomes the newest by this, also if no piece has changed)
  int result = point == DU_OLDER ? go_back(point, why, why_size) : 1;
  if (result == 1) {
    Snapshot sn = {.mode = SNAP_LOAD, .io = from_stream, .user = &s};
    resumed = pc_snapshot(machine, &sn) == 0;
    if (!resumed) { // (looked at before: no memory for it)
      snprintf(why, why_size, "no memory for the PC as it was kept");
      result = -1;
    }
  }
  free(block);
  if (result == 1) {
    psdk_print(0, "PC: it goes on where it was, %u ms", (unsigned)((psdk_uticks() - t0) / 1000));
  }
  return result;
}

int keep_start(PC *pc, const PglueStart *how, char *why, size_t why_size) {
  machine = pc;
  if (!disk_count) {
    return 0;
  }
  int cut_off = 0;
  for (int i = 0; i < disk_count; i++) {
    cut_off |= !du_was_closed(disks[i].undo);
  }
  if (cut_off) {
    psdk_print(0, "PC: the last session was cut off");
  }
  // back to the last shutdown: once, when the player has switched it on: it was off at a start before, which the disk's file
  // notes. (Not the other way round: a file that begins anew knows nothing, and a setting left on must do nothing then)
  const int asked = how->last_shutdown && du_noted(disks[0].undo, my_tag);
  const int back = asked ? DU_SHUTDOWN : LAST_END;
  if ((asked || (cut_off && how->go_back)) && go_back(back, why, why_size) < 0) {
    return -1;
  }
  if (du_set_note(disks[0].undo, my_tag, !how->last_shutdown) && asked) {
    snprintf(why, why_size, "%s.old can't be written: is the card full, or write-protected?", disks[0].image);
    return -1;
  }
  // (only if its disks haven't changed since)
  if (how->resume && !floppies && !asked && common(DU_NEWEST) && !pieces(DU_NEWEST)) {
    int damaged;
    int r = go_on(DU_NEWEST, &damaged, why, why_size);
    if (r == 0 && damaged) {
      r = go_on(DU_OLDER, &damaged, why, why_size);
    }
    if (r != 0) {
      return r;
    }
    // (the memory as pc_new() makes it)
    memset(pc->phys_mem, 0, 0xa0000);
    memset(pc->phys_mem + 0xc0000, 0, (size_t)pc->phys_mem_size - 0xc0000);
    memset(pc->vga_mem, 0, (size_t)pc->vga_mem_size);
  }
  return 0;
}

static int read_first(void *user, uint64_t sector, uint8_t *buf, int n) {
  return lseek(shell_fd, (off_t)sector * 512, SEEK_SET) < 0 || all(shell_fd, buf, (size_t)n * 512, 0) ? -1 : 0;
}
static int first_written(uint32_t sector, uint32_t count) { return du_before_write(disks[0].undo, sector, (int)count); }

int keep_changing(char *why, size_t why_size) {
  if (disk_count && disks[0].place == 0) {
    shell_fd = open(disks[0].image, O_RDONLY);
    if (shell_fd < 0) {
      snprintf(why, why_size, "%s can't be read", disks[0].image);
      return -1;
    }
    du_reader(disks[0].undo, read_first, NULL);
    du_syncing(disks[0].undo);
    win_shell_before_write = first_written;
  }
  return 0;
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

static int ide_undo(int i, DiskUndo *undo) {
  return ide_set_undo(disks[i].place < 2 ? machine->ide : machine->ide2, disks[i].place & 1, undo);
}

int keep_attach(char *why, size_t why_size) {
  for (int i = 0; i < disk_count; i++) {
    if (ide_undo(i, disks[i].undo)) { // (an image with a header of its own)
      while (i-- > 0) {
        ide_undo(i, NULL);
      }
      return no_record(why, why_size);
    }
  }
  return 0;
}

int keep_possible(void) { return disk_count && machine && !floppies; }

const void *keep_core(void) { return resumed ? core_kept : NULL; }

int keep_end(PglueEnd how, const void *core) {
  int result = how == PGLUE_KEEP ? -1 : 0;
  if (disk_count && machine) {
    int synced = 1;   // (0: the images may not have all that the PC wrote)
    for (int i = 0; i < disk_count; i++) {
      du_syncing(disks[i].undo);
      synced &= ide_sync(disks[i].place < 2 ? machine->ide : machine->ide2, disks[i].place & 1) == 0;
      du_synced(disks[i].undo);
    }
    if (how == PGLUE_SHUT_DOWN && synced) {
      const uint32_t this_one = any_number() | 1;
      for (int i = 0; i < disk_count; i++) {
        du_shut_down(disks[i].undo, this_one);
      }
    } else if (synced) {
      // a point for the disks, and the machine for it (in the file that doesn't have the newest one: that stays good until
      // this one is)
      const uint32_t t0 = psdk_uticks();
      const uint32_t this_one = (any_number() & ~1u) | 2 | (~du_file_id(disks[0].undo) & 1);
      const int kept = how == PGLUE_KEEP && !floppies && keep_write(this_one, core) == 0;
      for (int i = 0; i < disk_count; i++) {
        du_snapshot(disks[i].undo, this_one, kept ? my_tag : 0);
      }
      if (how == PGLUE_KEEP) {
        result = kept && common(DU_NEWEST) == this_one ? 0 : -1;
        psdk_print(result != 0, "PC: %s, %u ms", result ? "it can't be kept" : "kept as it is", (unsigned)((psdk_uticks() - t0) / 1000));
      }
    } else { // (for the next start, this one was cut off)
      while (disk_count) {
        du_cut_off(disks[--disk_count].undo);
      }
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

#ifdef DU_TEST
void keep_power_cut(void) { // (all of this is new after one)
  disk_count = 0;
  machine = NULL;
  resumed = 0;
  shell_fd = -1;
}
#endif
