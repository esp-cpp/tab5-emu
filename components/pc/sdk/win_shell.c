#include "win_shell.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

// A disk image's first FAT16 partition, as DOS and Windows 95 make them. Only
// what is needed here: names looked up (long ones too), a small file read, and
// written back where it is.

#define SECTOR 512
#define MOST_INI (32 * 1024)
#define MARK ";shell before the PC core's: " // (then the line as it was)

typedef struct {
  FILE *f;
  uint32_t fat, root, root_sectors, data, per_cluster, clusters;
  char *why;
  size_t why_size;
} Disk;

typedef struct {
  uint32_t sector, offset; // (its directory entry)
  uint32_t cluster, size;
  int is_dir;
  char name83[13];
} Entry;

static int fail(Disk *d, const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vsnprintf(d->why, d->why_size, fmt, args);
  va_end(args);
  return 0;
}
static uint32_t u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | u16(p + 2) << 16; }

static int read_at(Disk *d, uint32_t sector, void *to, uint32_t count) {
  return (fseek(d->f, (long)sector * SECTOR, SEEK_SET) == 0 && fread(to, SECTOR, count, d->f) == count) ||
         fail(d, "the disk image can't be read");
}
int (*win_shell_before_write)(uint32_t sector, uint32_t count);

static int write_at(Disk *d, uint32_t sector, const void *from, uint32_t count) {
  if (win_shell_before_write && win_shell_before_write(sector, count)) {
    return fail(d, "the record of the disk's changes can't be written");
  }
  return (fseek(d->f, (long)sector * SECTOR, SEEK_SET) == 0 && fwrite(from, SECTOR, count, d->f) == count &&
          fflush(d->f) == 0 && fsync(fileno(d->f)) == 0) ||
         fail(d, "the disk image can't be written");
}

static int open_disk(Disk *d) {
  uint8_t b[SECTOR];
  if (!read_at(d, 0, b, 1)) {
    return 0;
  }
  const uint32_t start = u32(b + 0x1be + 8);
  const int type = b[0x1be + 4];
  if (u16(b + 510) != 0xaa55 || (type != 4 && type != 6 && type != 0xe)) {
    return fail(d, "its first partition is not FAT16");
  }
  if (!read_at(d, start, b, 1)) {
    return 0;
  }
  const uint32_t reserved = u16(b + 14), fats = b[16], entries = u16(b + 17), fat_sectors = u16(b + 22);
  const uint32_t sectors = u16(b + 19) ? u16(b + 19) : u32(b + 32);
  d->per_cluster = b[13];
  if (u16(b + 510) != 0xaa55 || u16(b + 11) != SECTOR || !d->per_cluster || !reserved || !fats || !entries ||
      !fat_sectors || entries % 16) {
    return fail(d, "its first partition is not FAT16");
  }
  d->fat = start + reserved;
  d->root = d->fat + fats * fat_sectors;
  d->root_sectors = entries / 16;
  d->data = d->root + d->root_sectors;
  if (sectors <= d->data - start) {
    return fail(d, "its first partition is not FAT16");
  }
  d->clusters = (sectors - (d->data - start)) / d->per_cluster;
  if (d->clusters < 4085 || d->clusters >= 65525 || d->clusters + 2 > fat_sectors * 256) {
    return fail(d, "its first partition is not FAT16");
  }
  return 1;
}
static int valid(const Disk *d, uint32_t cluster) { return cluster >= 2 && cluster < d->clusters + 2; }
static uint32_t cluster_sector(const Disk *d, uint32_t cluster) { return d->data + (cluster - 2) * d->per_cluster; }
/// The cluster after this one (0: the last, or the disk can't be read)
static uint32_t next_cluster(Disk *d, uint32_t cluster) {
  uint8_t b[SECTOR];
  if (!read_at(d, d->fat + cluster / 256, b, 1)) {
    return 0;
  }
  const uint32_t next = u16(b + cluster % 256 * 2);
  return valid(d, next) ? next : 0;
}

/// `name` (n characters) in the directory at `cluster` (0: the root), by its
/// long or its short name
static int find(Disk *d, uint32_t cluster, const char *name, size_t n, Entry *e) {
  char full[256] = "";
  int sum = -1; // (of the short name the long one's parts belong to)
  uint32_t left = cluster ? d->clusters : 1; // (a chain in a circle ends)
  do {
    const uint32_t first = cluster ? cluster_sector(d, cluster) : d->root;
    const uint32_t count = cluster ? d->per_cluster : d->root_sectors;
    for (uint32_t s = 0; s < count; s++) {
      uint8_t b[SECTOR];
      if (!read_at(d, first + s, b, 1)) {
        return 0;
      }
      for (uint32_t o = 0; o < SECTOR; o += 32) {
        const uint8_t *p = b + o;
        if (!p[0]) {
          return fail(d, "%.*s is not on it", (int)n, name);
        }
        if (p[0] == 0xe5) {
          full[0] = 0;
          continue;
        }
        if (p[11] == 0x0f) { // a part of the long name, the last part first
          static const uint8_t at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
          const int part = (p[0] & 0x1f) - 1;
          if (p[0] & 0x40) {
            memset(full, 0, sizeof(full));
            sum = p[13];
          }
          for (int i = 0; i < 13 && part >= 0 && part * 13 + i < 255; i++) {
            const uint32_t c = u16(p + at[i]);
            full[part * 13 + i] = c == 0xffff ? 0 : c < 0x80 ? (char)c : c ? '?' : 0;
          }
          continue;
        }
        if (!(p[11] & 8)) { // (not the disk's own name)
          int k = 0;
          uint8_t own = 0;
          for (int i = 0; i < 11; i++) {
            own = (uint8_t)((own << 7 | own >> 1) + p[i]);
            if (i == 8 && p[8] != ' ') {
              e->name83[k++] = '.';
            }
            if (p[i] != ' ') {
              e->name83[k++] = (char)p[i];
            }
          }
          e->name83[k] = 0;
          if ((own == sum && strlen(full) == n && !strncasecmp(full, name, n)) ||
              (strlen(e->name83) == n && !strncasecmp(e->name83, name, n))) {
            e->sector = first + s;
            e->offset = o;
            e->cluster = u16(p + 26);
            e->size = u32(p + 28);
            e->is_dir = (p[11] & 0x10) != 0;
            return 1;
          }
        }
        full[0] = 0;
      }
    }
  } while (cluster && (cluster = next_cluster(d, cluster)) && --left);
  return fail(d, "%.*s is not on it", (int)n, name);
}

/// The file at `path` ("C:\..."); its short names to `path83` (Windows takes a
/// shell's name up to the first space)
static int find_path(Disk *d, const char *path, Entry *e, char *path83, size_t size) {
  if (strncasecmp(path, "C:\\", 3) != 0) {
    return fail(d, "%s is not a file on C:", path);
  }
  size_t used = (size_t)snprintf(path83, size, "C:");
  uint32_t dir = 0;
  for (path += 3;;) {
    const size_t n = strcspn(path, "\\");
    if (!n) {
      return fail(d, "a name is missing in its path");
    }
    if (!find(d, dir, path, n, e)) {
      return 0;
    }
    used += (size_t)snprintf(path83 + (used < size ? used : size - 1), used < size ? size - used : 1, "\\%s", e->name83);
    if (used >= size) {
      return fail(d, "its path is too long");
    }
    path += n;
    if (!*path) {
      return !e->is_dir || fail(d, "%s is a folder", path83);
    }
    path++;
    if (!e->is_dir || !valid(d, e->cluster)) {
      return fail(d, "%s is not a folder", path83);
    }
    dir = e->cluster;
  }
}

/// A small file's clusters, read or written; false: longer than they hold
static int file_io(Disk *d, const Entry *e, char *data, uint32_t bytes, int write) {
  uint32_t cluster = e->cluster;
  for (uint32_t done = 0; done < bytes; done += d->per_cluster * SECTOR) {
    if (!valid(d, cluster)) {
      return fail(d, "SYSTEM.INI has no room for it");
    }
    const uint32_t left = (bytes - done + SECTOR - 1) / SECTOR;
    const uint32_t count = left < d->per_cluster ? left : d->per_cluster;
    if (!(write ? write_at(d, cluster_sector(d, cluster), data + done, count)
                : read_at(d, cluster_sector(d, cluster), data + done, count))) {
      return 0;
    }
    if (done + d->per_cluster * SECTOR < bytes) {
      cluster = next_cluster(d, cluster);
    }
  }
  return 1;
}
static uint32_t room(Disk *d, const Entry *e) {
  uint32_t bytes = 0;
  for (uint32_t c = e->cluster; valid(d, c) && bytes < MOST_INI; c = next_cluster(d, c)) {
    bytes += d->per_cluster * SECTOR;
  }
  return bytes;
}

// What the text was, beside the image while it is being changed: a start after
// one that did not get to its end (the power went) puts it back
typedef struct {
  char magic[8];
  uint32_t sector, offset, cluster, size;
} Undo;
static const char kUndo[8] = "PCSHELL";

static int undo_path(const char *image, char *path, size_t size) {
  return snprintf(path, size, "%s.undo", image) < (int)size;
}
static uint32_t whole_sectors(uint32_t bytes) { return (bytes + SECTOR - 1) / SECTOR * SECTOR; }
static int set_size(Disk *d, const Entry *e, uint32_t size) {
  uint8_t b[SECTOR];
  if (!read_at(d, e->sector, b, 1)) {
    return 0;
  }
  for (int i = 0; i < 4; i++) {
    b[e->offset + 28 + i] = (uint8_t)(size >> 8 * i);
  }
  return write_at(d, e->sector, b, 1);
}
/// text: the file's sectors as they are
static int keep_undo(Disk *d, const char *image, const Entry *e, const char *text) {
  char path[300];
  Undo u = {.sector = e->sector, .offset = e->offset, .cluster = e->cluster, .size = e->size};
  memcpy(u.magic, kUndo, sizeof(u.magic));
  FILE *f = undo_path(image, path, sizeof(path)) ? fopen(path, "wb") : NULL;
  int ok = f && fwrite(&u, sizeof(u), 1, f) == 1 && fwrite(text, whole_sectors(e->size), 1, f) == 1;
  if (f && fclose(f) != 0) {
    ok = 0;
  }
  return ok || fail(d, "no room on the card for a copy of SYSTEM.INI");
}
static void drop_undo(const char *image) {
  char path[300];
  if (undo_path(image, path, sizeof(path))) {
    remove(path);
  }
}
/// false: there is one, and it could not be put back
static int recover(Disk *d, const char *image, char *text) {
  char path[300];
  Undo u;
  FILE *f = undo_path(image, path, sizeof(path)) ? fopen(path, "rb") : NULL;
  if (!f) {
    return 1;
  }
  // (one that isn't whole: the image was not touched yet)
  const int whole = fread(&u, sizeof(u), 1, f) == 1 && !memcmp(u.magic, kUndo, sizeof(u.magic)) && u.size &&
                    u.size <= MOST_INI && u.offset < SECTOR && u.sector >= d->root &&
                    u.sector < cluster_sector(d, d->clusters + 2) && fread(text, whole_sectors(u.size), 1, f) == 1;
  fclose(f);
  uint8_t b[SECTOR];
  if (whole) {
    if (!read_at(d, u.sector, b, 1)) {
      return 0;
    }
    // (only to the same file of the same disk)
    if (!memcmp(b + u.offset, "SYSTEM  INI", 11) && u16(b + u.offset + 26) == u.cluster) {
      const Entry e = {.sector = u.sector, .offset = u.offset, .cluster = u.cluster, .size = u.size};
      if (!file_io(d, &e, text, u.size, 1) || !set_size(d, &e, u.size)) {
        return 0;
      }
    }
  }
  remove(path);
  return 1;
}

/// A line of the text from `at` on (its length without the line's end)
static size_t line_length(const char *at) { return strcspn(at, "\r\n"); }
static char *next_line(char *at) {
  at += line_length(at);
  at += *at == '\r';
  at += *at == '\n';
  return at;
}
/// bytes [from, from + old) of the text become `text`
static int replace(char *all, size_t size, char *from, size_t old, const char *text) {
  const size_t n = strlen(text), rest = strlen(from + old) + 1;
  if ((size_t)(from - all) + n + rest > size) {
    return 0;
  }
  memmove(from + n, from + old, rest);
  memcpy(from, text, n);
  return 1;
}

/// Is it a line "shell = ..."?
static int is_shell(const char *l) {
  l += strspn(l, " \t");
  if (strncasecmp(l, "shell", 5) != 0) {
    return 0;
  }
  l += 5;
  return l[strspn(l, " \t")] == '=';
}

/// [boot]'s shell= line in `ini`: `shell83`, or the one before it again (NULL).
/// 1 changed, 0 nothing to do, -1 with d->why
static int edit(Disk *d, char *ini, size_t size, const char *shell83) {
  char *shell = NULL, *mark = NULL;
  int boot = 0;
  for (char *l = ini; *l; l = next_line(l)) {
    const size_t n = line_length(l);
    if (*l == '[') {
      boot = n >= 6 && !strncasecmp(l, "[boot]", 6);
    } else if (boot && is_shell(l)) {
      if (shell) {
        fail(d, "SYSTEM.INI has two shells");
        return -1;
      }
      shell = l;
    } else if (boot && !strncmp(l, MARK, strlen(MARK))) {
      mark = l;
    }
  }
  char line[300], text[640];
  if (mark && (!shell || mark != next_line(shell))) {
    // (somebody else changed it: first the line as it was, where the mark is, and no other)
    const size_t n = line_length(mark);
    snprintf(text, sizeof(text), "%.*s", (int)(n - strlen(MARK)), mark + strlen(MARK));
    if (shell && shell > mark) { // (the later one first, so that the other stays where it is)
      replace(ini, size, shell, (size_t)(next_line(shell) - shell), "");
    }
    replace(ini, size, mark, n, text);
    if (shell && shell < mark) {
      replace(ini, size, shell, (size_t)(next_line(shell) - shell), "");
    }
    const int more = shell83 ? edit(d, ini, size, shell83) : 0;
    return more < 0 ? -1 : 1;
  }
  if (!shell) {
    fail(d, "SYSTEM.INI has no shell=");
    return -1;
  }
  const size_t old = line_length(shell);
  if (!shell83) {
    if (!mark) {
      return 0;
    }
    // (the line as it was: from the mark to its end, in place of both)
    const size_t n = line_length(mark) - strlen(MARK);
    snprintf(text, sizeof(text), "%.*s", (int)n, mark + strlen(MARK));
    return replace(ini, size, shell, (size_t)(mark + line_length(mark) - shell), text) ? 1 : -1;
  }
  snprintf(line, sizeof(line), "shell=%s", shell83);
  if (strlen(line) == old && !strncmp(shell, line, old)) {
    return 0; // (whoever wrote it)
  }
  if (mark) {
    snprintf(text, sizeof(text), "%s", line);
  } else if (snprintf(text, sizeof(text), "%s\r\n" MARK "%.*s", line, (int)old, shell) >= (int)sizeof(text)) {
    fail(d, "SYSTEM.INI's shell= was not understood");
    return -1;
  }
  if (!replace(ini, size, shell, old, text)) {
    fail(d, "SYSTEM.INI has no room for it");
    return -1;
  }
  return 1;
}

int win_shell(const char *image, const char *program, char *why, size_t why_size) {
  Disk d = {.why = why, .why_size = why_size};
  Entry e;
  char shell83[160], where[32];
  int result = -1;
  why[0] = 0;
  d.f = fopen(image, "r+b");
  char *ini = malloc(MOST_INI + 1);
  if (!d.f || !ini) {
    fail(&d, d.f ? "no memory" : "the disk image can't be opened");
  } else if (!open_disk(&d)) {
    result = program ? -1 : 0; // (no Windows of this kind: no program in its place either)
  } else if (!recover(&d, image, ini)) {
    fail(&d, "SYSTEM.INI, half changed, could not be put back");
    result = -2;
  } else if (program && !find_path(&d, program, &e, shell83, sizeof(shell83))) {
    result = -1;
  } else if (!find_path(&d, "C:\\WINDOWS\\SYSTEM.INI", &e, where, sizeof(where))) {
    result = program ? -1 : 0;
  } else {
    const uint32_t most = room(&d, &e);
    if (!e.size || e.size > most || most > MOST_INI) {
      fail(&d, "SYSTEM.INI is empty or too long");
    } else if (file_io(&d, &e, ini, e.size, 0)) {
      // (as it is in its sectors, for the undo; then the text alone)
      char *const was = malloc(whole_sectors(e.size));
      if (was) {
        memcpy(was, ini, whole_sectors(e.size));
      }
      memset(ini + e.size, 0, MOST_INI + 1 - e.size);
      if (!was) {
        fail(&d, "no memory");
      } else if (strlen(ini) != e.size) {
        fail(&d, "SYSTEM.INI is not a text");
      } else {
        result = edit(&d, ini, most, program ? shell83 : NULL);
      }
      if (result > 0) {
        const uint32_t size = (uint32_t)strlen(ini);
        memset(ini + size, 0, MOST_INI + 1 - size);
        if (!keep_undo(&d, image, &e, was)) {
          drop_undo(image);
          result = -1;
        } else if (file_io(&d, &e, ini, size > e.size ? size : e.size, 1) && set_size(&d, &e, size)) {
          drop_undo(image);
        } else {
          result = -2; // (the undo stays, for the next call)
        }
      }
      free(was);
    }
  }
  free(ini);
  if (d.f) {
    fclose(d.f);
  }
  return result;
}
