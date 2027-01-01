// pc_keep.c with diskundo.c, under QEMU: random sessions of three PCs with the same disk images (one of them with a floppy; every
// fourth run has two disks), whose settings change; the power goes and the card fails anywhere (tiny386's rv32bench/testfiles.h),
// files are damaged, the images are changed by others, or, in the middle of a way back, changed or replaced by backups; in every
// fifth run or so the record of what the images had is soon full. After each start:
//   0. each image is one that was there once, as a whole: at a session's start or end, or when it was cut off. No excuses;
//   1. a machine that goes on finds the disks it had, and its memory;
//   2. the images are what they were before the start, unless the player wanted them back, or a kept machine's file was damaged;
//   3. going back leads to where the last session ended, or where the PC was shut down, and all images go, or none.
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "diskundo.h"
#include "pc_keep.h"
#include "win_shell.h"

// two images, one after the other in memory
#define S1 (64 * 36 + 21)
#define S2 (64 * 14 + 5)
#define SECTORS (S1 + S2)
#define BYTES (SECTORS * 512)
static const char *const kImage = "disk.img", *const kImage2 = "disk2.img";
static const uint32_t kFrom[2] = {0, S1}, kSectors[2] = {S1, S2};
static int disks_used = 1;
uint32_t test_most_old = 192u << 20;   // (pc_keep.c's)

#include "testfiles.h"

#define RAM (1 << 20)
#define VRAM (64 << 10)

static uint32_t hash(const void *p, size_t n) {
  const uint32_t *w = p;
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n / 4; i++) h = (h ^ w[i]) * 16777619u, h ^= h >> 13;
  return h;
}
static unsigned long starts, went_on, went_older, went_back, went_shutdown, cold, refused, restored, halves, deleted, stayed;
static void must(int ok, const char *what) {
  if (!ok) { printf("keeptest: WRONG: %s (after %lu starts, %lu writes, %lu cuts, %lu errors)\n", what, starts, writes, cuts, fails); exit(1); }
}

// ---- what pc_keep.c calls
static int talk;
void psdk_print(int error, const char *fmt, ...) {
  if (!talk) return;
  va_list a;
  va_start(a, fmt);
  printf("      ");
  vprintf(fmt, a);
  printf("\n");
  va_end(a);
}
uint32_t psdk_uticks(void) { return rnd(0); }
int (*win_shell_before_write)(uint32_t sector, uint32_t count);

void keep_power_cut(void);
static struct { uint32_t disk, ram; } guest;    // (what the machine knows: its disks' sum, its memory's)
int pc_snapshot_memory(PC *pc, Snapshot *sn) {
  snap_bytes(sn, pc->phys_mem, 0xa0000);
  snap_bytes(sn, pc->phys_mem + 0xc0000, RAM - 0xc0000);
  snap_bytes(sn, pc->vga_mem, VRAM);
  return sn->error ? -1 : 0;
}
int pc_snapshot(PC *pc, Snapshot *sn) {
  static uint8_t more[5000];
  snap_section(sn, "TEST", 1);
  SNAP(guest);
  snap_bytes(sn, more, sizeof(more));
  snap_section(sn, "END ", 1);
  return sn->error ? -1 : 0;
}
static int image_fd[2] = {-1, -1};
static DiskUndo *undo[2];
static int reader(void *user, uint64_t sector, uint8_t *buf, int n) {
  const int fd = image_fd[(intptr_t)user];
  return lseek(fd, sector * 512, SEEK_SET) < 0 || read(fd, buf, n * 512) != n * 512;
}
int ide_set_undo(IDEIFState *s, int drive, DiskUndo *u) {
  must(drive < disks_used, "a disk there isn't");
  undo[drive] = u;
  if (u) du_reader(u, reader, (void *)(intptr_t)drive);
  return 0;
}
int ide_sync(IDEIFState *s, int drive) {
  const int missing = fail >= 0 && rnd(8) == 0;   // (the card didn't take the last writes)
  fails += missing;
  return t_fsync(image_fd[drive]) || missing ? -1 : 0;
}
static void open_images(void) {
  for (int d = 0; d < disks_used; d++) image_fd[d] = t_open(d ? kImage2 : kImage, O_RDWR);
}
static void close_images(void) {
  for (int d = 0; d < disks_used; d++) t_close(image_fd[d]), image_fd[d] = -1;
}

// ---- the images, and what they were
static uint8_t *now, *disk, *ram, *vram;
static uint8_t *of(uint8_t *all, int d) { return all + kFrom[d] * 512; }
static uint32_t size_of(int d) { return kSectors[d] * 512; }
static int same(int d) { return !memcmp(of(disk, d), of(now, d), size_of(d)); }
static void write_whole(int d, const uint8_t *from) {
  FILE *f = fopen(d ? kImage2 : kImage, "wb");
  fwrite(from, 1, size_of(d), f);
  fclose(f);
}
// each state an image had as a whole
static uint32_t *states[2], states_n[2];
#define STATES 4096
static void a_state(int d) {
  states[d][states_n[d]++ % STATES] = hash(of(now, d), size_of(d));
}
static int was_there(int d) {   // (on the card now)
  const uint32_t h = hash(of(disk, d), size_of(d));
  for (uint32_t i = 0; i < STATES && i < states_n[d]; i++)
    if (states[d][i] == h) return 1;
  return 0;
}
static void read_disks(void) {
  for (int d = 0; d < 2; d++) {
    FILE *f = fopen(d ? kImage2 : kImage, "rb");
    if (!f || fread(of(disk, d), 1, size_of(d), f) != size_of(d)) { printf("keeptest: no image\n"); exit(1); }
    fclose(f);
  }
}
static void rule_0(const char *when) {
  for (int d = 0; d < disks_used; d++) {
    const int there = was_there(d);
    if (!there) printf("keeptest: disk %d %s\n", d, when);
    must(there, "an image that never was, as a whole");
  }
}
// what they were at the last session's end, and at the last shutdown; more than one if an end was cut off or had an error
typedef struct { uint8_t *was[12]; int n; } Points;
static Points ends[2], shuts[2];
static void add_was(Points *p, int d, const uint8_t *was) {
  uint8_t *b = p->was[11];
  for (int i = 11; i > 0; i--) p->was[i] = p->was[i - 1];
  p->was[0] = b;
  memcpy(b, was, size_of(d));
  if (p->n < 12) p->n++;
}
static void add(Points *p, int d) { add_was(p, d, of(now, d)); }
static void only(Points *p, int d) { p->n = 0; add(p, d); }
static int is(const Points *p, int d, const uint8_t *at) {
  for (int i = 0; i < p->n; i++)
    if (!memcmp(p->was[i], at, size_of(d))) return 1;
  return 0;
}
// (now and then the trouble comes at a moment where much depends on it)
static void trouble(int one_in) {
  if (rnd(one_in)) return;
  if (rnd(3)) fail = rnd(5), fail_more = rnd(8);
  else cut = rnd(8);
}
static volatile struct { uint32_t sector, n; } writing;
static void put(int d, uint32_t s, uint32_t n) {   // (recorded before by the caller)
  static uint8_t data[64 * 512];
  for (uint32_t i = 0; i < n * 128; i++) ((uint32_t *)data)[i] = rnd(0);
  lseek(image_fd[d], s * 512, SEEK_SET);
  writing.sector = kFrom[d] + s;
  writing.n = n;
  t_write(image_fd[d], data, n * 512);
  writing.n = 0;
  memcpy(of(now, d) + s * 512, data, n * 512);
}

int main(void) {
  now = malloc(BYTES);
  disk = malloc(BYTES);
  for (int d = 0; d < 2; d++) {
    states[d] = malloc(STATES * 4);
    for (int i = 0; i < 12; i++) ends[d].was[i] = malloc(size_of(d)), shuts[d].was[i] = malloc(size_of(d));
  }
  ram = malloc(RAM);
  vram = malloc(VRAM);
  FILE *c = fopen("keeptest.cfg", "r");
  long seed = 1, rounds = 200;
  if (c) { fscanf(c, "%ld %ld %d", &seed, &rounds, &talk); fclose(c); }
  rnd_state = seed * 2654435761u | 1;
  disks_used = seed % 4 == 1 ? 2 : 1;
  const int little = seed % 5 == 0 || seed % 8 == 1;   // (these runs: more is written since a point than the record takes)
  if (little) test_most_old = 33280 * (disks_used > 1 ? 10 : 40);
  for (int i = 0; i < BYTES / 4; i++) ((uint32_t *)now)[i] = rnd(0);
  for (int d = 0; d < 2; d++) write_whole(d, of(now, d)), add(&ends[d], d), add(&shuts[d], d), a_state(d);
  const int calm = seed % 3 == 0 || seed % 8 == 1;   // (these runs: mostly one PC, few cuts, but its files go bad: the older machine's turn)
  static const char *const inis[3] = {"a.pc", "b.pc", "c.pc"};
  static volatile int maybe[3];      // was_off isn't sure: the record began anew, or an error came
  static volatile int resume[3] = {1, 1, 1}, back[3], shut[3], was_off[3], mem[3] = {12, 12, 12};
  static volatile int cut_off;       // the last session was, or may have been
  static volatile int unsure;        // 1: an error or a cut in the end of the last session: it may have been its end, or not
  static volatile int spoiled;       // files were damaged since the last shutdown, or an error left the record void
  static volatile int moving;        // the images may be on their way back
  static volatile int others[2];
  static volatile int replaced[2];   // in the middle of a way back: a backup is in the image's place
  static volatile int half[2];       // or others changed it there, and it's half of an image
  static volatile long end_at[2], shut_at[2];   // which session's end, which shutdown the images' points are: the same, or they stay
  static volatile int end_known = 1, shut_known = 1;   // (not while one of them is being written)
  static volatile unsigned long fails_before;
  static volatile int damaged_kept;  // a kept machine's file went bad (until a session ends well)
  for (volatile long round = 0; round < rounds; round++) {
    // (that start didn't get far, or the card failed: which records are new?)
    if (starts == 1 || others[0] || others[1] || moving || fails != fails_before) end_known = shut_known = 0;
    if (setjmp(power)) {
      if (fails != fails_before) spoiled = 1;
      read_disks();
      if (writing.n) {
        for (uint32_t s = writing.sector; s < writing.sector + writing.n; s++) memcpy(now + s * 512, disk + s * 512, 512);
        writing.n = 0;
      }
      for (int d = 0; d < disks_used; d++) {
        if (!moving) {
          must(same(d), "the image after a power cut");
          a_state(d);
        }
        image_fd[d] = -1;
      }
      keep_power_cut();
      if (talk) printf("%ld: the power went\n", round);
      continue;
    }
    cut = rnd(3) == 0 || (calm && rnd(5)) ? -1 : (long)rnd(rnd(4) ? 120 : 12);
    fail = rnd(6) || (calm && rnd(4)) ? -1 : (long)rnd(rnd(3) ? 90 : 10);
    fail_more = rnd(3) ? (long)rnd(6) : 1000000;
    failing = 0;
    const unsigned long failed = fails;
    fails_before = fails;
    if (!moving && rnd(calm ? 5 : 14) == 0) {   // a file goes bad
      const int which = calm && rnd(8) ? 1 : rnd(4);
      if (which == 0) { damage(rnd(disks_used) ? "disk2.img.old" : "disk.img.old", rnd(3) ? 32768 : 0, 1 << 30); spoiled = 1; end_known = shut_known = 0; }
      else {
        char path[20];
        sprintf(path, "%s.kept%lu", inis[which - 1], (unsigned long)rnd(2));
        if (rnd(4)) damage(path, 0, rnd(2) ? 4096 : 1 << 30), damaged_kept |= 1 << (which - 1);
        else remove(path);
      }
    }
    if (rnd(moving ? 3 : 25) == 0) {
      const int d = rnd(disks_used);
      if (!moving) {   // the image is changed by others
        clock_now += 7200;
        of(now, d)[rnd(size_of(d))] ^= 1 + rnd(255);
        write_whole(d, of(now, d));
        *(d ? &image2_time : &image_time) = clock_now & ~1;
        others[d] = 1;
        a_state(d);
      } else if (rnd(2)) {   // or a way back was cut off, and half of the image is changed by others
        read_disks();
        uint8_t *const at = of(disk, d);
        int n = 0;
        if (!replaced[d] && !half[d] && !was_there(d))
          for (uint32_t s = 0; s < size_of(d); s += 32768)   // (those that went back already have a record, for certain)
            n += !!memcmp(at + s, of(now, d) + s, s + 32768 < size_of(d) ? 32768 : size_of(d) - s);
        if (n >= 2) {   // (one alone may be the one that was being written)
          for (uint32_t s = 0; s < size_of(d); s += 32768)
            if (memcmp(at + s, of(now, d) + s, s + 32768 < size_of(d) ? 32768 : size_of(d) - s)) at[s + rnd(512)] ^= 1 + rnd(255);
          write_whole(d, at);
          clock_now += 7200;
          *(d ? &image2_time : &image_time) = clock_now & ~1;
          half[d] = spoiled = 1;
          halves++;
        }
      } else if (!half[d]) {   // or a backup is put in its place
        const Points *p = rnd(2) ? &ends[d] : &shuts[d];
        memcpy(of(now, d), p->was[rnd(p->n)], size_of(d));
        write_whole(d, of(now, d));
        clock_now += 4;   // (a copy has a time of its own, by whatever clock)
        *(d ? &image2_time : &image_time) = (rnd(2) ? clock_now : clock_now - 5000) & ~1;
        replaced[d] = spoiled = 1;
        restored++;
      }
    }
    const int me = rnd(calm ? 12 : 3) ? 0 : 1 + rnd(2);
    if (rnd(calm ? 40 : 6) == 0) resume[me] = !resume[me];
    if (rnd(6) == 0) back[me] = !back[me];
    if (rnd(calm && !little ? 25 : 6) == 0) shut[me] = !shut[me];
    if (rnd(calm ? 60 : 12) == 0) mem[me] = mem[me] == 12 ? 14 : 12;
    static PCConfig conf;
    conf = (PCConfig){.mem_size = mem[me] << 20, .vga_mem_size = 1 << 20, .disks = {kImage, disks_used > 1 ? kImage2 : NULL}, .fdd = {me == 2 ? "floppy.img" : NULL}, .cpu_gen = 5, .fpu = 1};
    static PC pc;
    static IDEIFState ide, ide2;
    pc = (PC){&ide, &ide2, (char *)ram, RAM, (char *)vram, VRAM};
    memset(ram, 0, RAM);
    memset(vram, 0, VRAM);
    memset(&guest, 0, sizeof(guest));
    undo[0] = undo[1] = NULL;
    win_shell_before_write = NULL;
    starts++;
    char why[200] = "";
    const PglueStart how = {.resume = resume[me], .go_back = back[me], .last_shutdown = shut[me]};
    if (talk) printf("%ld: %s resume %d back %d shutdown %d; cut off %d unsure %d spoiled %d moving %d others %d %d\n", round, inis[me], resume[me], back[me], shut[me], cut_off, unsure, spoiled, moving, others[0], others[1]);
    if (others[0] || others[1] || spoiled) maybe[0] = maybe[1] = maybe[2] = 1;
    const int was_moving = moving, was_cut = cut_off, was_unsure = unsure, any_others = others[0] || others[1];
    const int asked = shut[me] && (was_off[me] || maybe[me]), sure_asked = shut[me] && was_off[me] && !maybe[me];
    // (from here on the images may be others; and if the power goes, whether this was a session is open)
    moving = unsure = maybe[me] = 1;
    if (asked)   // (then the last end may be the shutdown)
      for (int d = 0; d < disks_used; d++)
        for (int i = 0; i < shuts[d].n && i < 4; i++) add_was(&ends[d], d, shuts[d].was[i]);
    if (keep_open(&conf, inis[me], why, sizeof(why))) {
      must(fails != failed || spoiled, "a start refused");
      refused++;
      spoiled = 1;   // (its record may be void now, or not)
      if (talk) printf("   refused: %s\n", why);
      read_disks();
      if (!was_moving) {
        for (int d = 0; d < disks_used; d++) must(same(d), "the image after a refused start");
        moving = 0;
      }
      if (fails == failed && was_moving) {   // (then it says what to do, and the player does it: a backup, without .old)
        must(strstr(why, "delete its .old file") != NULL, "a refused start says what to do");
        for (int d = 0; d < disks_used; d++)
          if (half[d] || replaced[d]) {
            if (half[d]) memcpy(of(now, d), shuts[d].was[0], size_of(d));
            write_whole(d, of(now, d));
            remove(d ? "disk2.img.old" : "disk.img.old");
            half[d] = replaced[d] = 0;
            others[d] = 1;
            deleted++;
          }
      }
      continue;
    }
    read_disks();
    for (int d = 0; d < disks_used; d++) {
      must(!half[d], "half of an image, changed by others, taken for a whole one");
      replaced[d] = 0;
    }
    rule_0("after keep_open()");
    for (int d = 0; d < disks_used; d++) {
      if (was_moving && !same(d)) {   // (a way back that was finished)
        must(is(&ends[d], d, of(disk, d)) || is(&shuts[d], d, of(disk, d)) || damaged_kept || spoiled, "a way back finished");
        memcpy(of(now, d), of(disk, d), size_of(d));
        add(&ends[d], d);
      }
      must(same(d), "the image after keep_open()");
      if (others[d]) only(&ends[d], d), only(&shuts[d], d);
      if (others[d] || starts == 1) end_at[d] = shut_at[d] = -starts;   // (a new record: as it was found)
    }
    if (others[0]) was_off[0] = was_off[1] = was_off[2] = 0;
    open_images();
    trouble(asked || back[me] ? 3 : 12);
    const int r = keep_start(&pc, &how, why, sizeof(why));
    read_disks();
    if (r < 0) {
      must(fails != failed || spoiled, "a start refused by keep_start()");
      refused++;
      spoiled = 1;
      if (talk) printf("   refused: %s\n", why);
      close_images();
      keep_leave();
      continue;   // (moving: they may be half way)
    }
    moving = 0;
    if (fails != failed) spoiled = 1;
    rule_0("after keep_start()");
    const int clean = !was_unsure && !spoiled && !was_moving && !any_others && fails == failed;   // (then it must be exactly so)
    const int wanted = back[me] && (was_cut || was_unsure || any_others);
    if (r == 1) {
      must(guest.disk == hash(disk, disks_used > 1 ? BYTES : size_of(0)), "a machine goes on with a disk that isn't its own");
      must(guest.ram == (hash(ram, 0xa0000) ^ hash(ram + 0xc0000, RAM - 0xc0000) ^ hash(vram, VRAM)), "a machine goes on with another memory");
      must(resume[me] && me != 2, "a machine goes on that shouldn't");
      went_on++;
    } else {
      for (int i = 0; i < RAM; i += 4096) must(ram[i] == 0 || (i >= 0xa0000 && i < 0xc0000), "a new machine's memory isn't empty");
      cold++;
    }
    int counted = 0, stays = 0;
    if (r == 0 && disks_used > 1 && !was_moving && !any_others && fails == failed && (!same(0) || !same(1))) {
      const int one_shutdown = !shut_known || shut_at[0] == shut_at[1], one_end = !end_known || end_at[0] == end_at[1];
      must((asked && one_shutdown) || (wanted && one_end), "the images went back to two different moments");
    }
    if (clean && r == 0 && (sure_asked || (wanted && !asked))) {   // (too much was written since, for one of them? Or they have no
                                                                   // moment in common, after others changed one)
      int went = 0;
      const int in_common = disks_used == 1 || (sure_asked ? shut_at[0] == shut_at[1] : end_at[0] == end_at[1]);
      for (int d = 0; d < disks_used; d++) {
        went |= !same(d);
        stays |= !is(sure_asked ? &shuts[d] : &ends[d], d, of(disk, d));
      }
      must(!went || !stays, "an image went back, and the other one didn't");
      if (sure_asked ? shut_known : end_known)
        must(!stays || little || !in_common, "it didn't go back");
      stayed += stays;
    }
    for (int d = 0; d < disks_used; d++) {
      const uint8_t *is_now = of(disk, d);
      if (!same(d)) {
        unsigned long *count = NULL;
        if (asked && (is(&shuts[d], d, is_now) || !clean)) count = &went_shutdown;
        else if (wanted && (is(&ends[d], d, is_now) || !clean)) count = &went_back;
        else if (r == 1 && ((damaged_kept >> me & 1) || fails != failed)) count = &went_older;
        else must(0, "the disk went back for no reason, or to where it shouldn't");
        *count += !counted;
        counted = 1;
        must(!clean || !sure_asked || is(&shuts[d], d, is_now), "back to the last shutdown, and it isn't");
        memcpy(of(now, d), is_now, size_of(d));
        if (clean) ends[d].n = 0;   // (that is the last end now)
        add(&ends[d], d);
      } else if (clean && !stays) {
        if (sure_asked) must(is(&shuts[d], d, is_now), "it didn't go back to the last shutdown");
        else if (wanted && !asked) must(is(&ends[d], d, is_now), "it didn't go back to the last session's end");
        if (sure_asked) only(&ends[d], d), end_at[d] = shut_at[d], end_known = shut_known;
      }
      others[d] = 0;
    }
    if (sure_asked && clean) must(r == 0, "a machine goes on after the way back to the last shutdown");
    was_off[me] = !shut[me];
    maybe[me] = fails != failed || spoiled;
    if (talk) printf("   %s\n", r == 1 ? "goes on" : "starts");
    cut_off = 1;
    unsure = fails != failed;
    trouble(12);
    if (r == 0) {   // win_shell()
      if (keep_changing(why, sizeof(why))) {
        must(fails != failed, "keep_changing()");
        unsure = 1;
        close_images();
        keep_leave();
        spoiled = 1;
        continue;
      }
      if (rnd(3) == 0) {
        const uint32_t s = rnd(S1);
        if (!win_shell_before_write || !win_shell_before_write(s, 1)) put(0, s, 1);
      }
      t_fsync(image_fd[0]);
      keep_changed();
    }
    if (rnd(20) == 0) {   // (the start fails after all)
      unsure = 1;
      close_images();
      keep_leave();
      if (fails != failed) spoiled = 1;
      for (int d = 0; d < disks_used; d++) a_state(d);
      continue;
    }
    if (keep_attach(why, sizeof(why))) must(0, "keep_attach()");
    for (int k = rnd(30); k > 0; k--) {
      const int d = little && disks_used > 1 && rnd(4) ? 1 : rnd(disks_used);
      const uint32_t n = 1 + rnd(rnd(4) ? 16 : 64), s = rnd(kSectors[d] - n);
      if (undo[d] && du_before_write(undo[d], s, n)) continue;
      put(d, s, n);
    }
    // its end
    for (int d = 0; d < disks_used; d++) a_state(d);
    for (int i = 0; i < RAM; i += 4096) if (i < 0xa0000 || i >= 0xc0000) *(uint32_t *)(ram + i) = rnd(0);
    *(uint32_t *)vram = rnd(0);
    guest.disk = hash(now, disks_used > 1 ? BYTES : size_of(0));
    guest.ram = hash(ram, 0xa0000) ^ hash(ram + 0xc0000, RAM - 0xc0000) ^ hash(vram, VRAM);
    static uint8_t core[PGLUE_KEEP_BYTES];
    const PglueEnd end = rnd(6) == 0 ? PGLUE_SHUT_DOWN : resume[me] ? PGLUE_KEEP : PGLUE_DROP;
    unsure = 1;   // (while it ends)
    end_known = 0;
    if (end == PGLUE_SHUT_DOWN) shut_known = 0;
    for (int d = 0; d < disks_used; d++) {
      add(&ends[d], d);
      if (end == PGLUE_SHUT_DOWN) add(&shuts[d], d);
    }
    const int recorded = undo[0] != NULL;
    trouble(12);
    const int e = keep_end(end, core);
    close_images();
    if (fails == failed) {
      damaged_kept &= ~(1 << me);
      for (int d = 0; d < disks_used; d++) {
        ends[d].n = 1;
        if (end == PGLUE_SHUT_DOWN) shuts[d].n = 1;
        end_at[d] = starts;
        if (end == PGLUE_SHUT_DOWN) shut_at[d] = starts;
      }
      end_known = 1;
      if (end == PGLUE_SHUT_DOWN) shut_known = 1;
      if (end == PGLUE_SHUT_DOWN) spoiled = 0;
    }
    unsure = fails != failed;
    if (unsure) spoiled = 1;
    cut_off = 0;
    if (talk) printf("   ended: %s, %d\n", end == PGLUE_SHUT_DOWN ? "shut down" : end == PGLUE_KEEP ? "kept" : "dropped", e);
    must(e == 0 || fails != failed || me == 2 || !recorded, "it can't be kept");
    cut = -1;
  }
  printf("keeptest: seed %ld fine: %lu starts: %lu went on, %lu from the beginning, %lu refused; the disk back: %lu a session, %lu to a "
         "shutdown, %lu with an older machine; %lu power cuts, %lu errors; in a way back %lu backups put in place, %lu images changed, %lu files deleted; too "
         "much written for one %lu\n", seed, starts, went_on, cold, refused, went_back, went_shutdown, went_older, cuts, fails, restored, halves, deleted, stayed);
  return 0;
}
