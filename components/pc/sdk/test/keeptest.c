// pc_keep.c with diskundo.c, under QEMU: random sessions of three PCs with the same disk image (one of them with a floppy), whose
// settings change; the power goes and the card fails anywhere (tiny386's rv32bench/testfiles.h), files are damaged, the image is
// changed by others. After each start:
//   1. a machine that goes on finds the disk it had, and its memory;
//   2. the image is what it was before the start, unless the player wanted it back, or a kept machine's file was damaged;
//   3. going back leads to where the last session ended, or where the PC was shut down.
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

#define SECTORS (64 * 48 + 21)
#define BYTES (SECTORS * 512)
static const char *const kImage = "disk.img";

#include "testfiles.h"

#define RAM (1 << 20)
#define VRAM (64 << 10)

static uint32_t hash(const void *p, size_t n) {
  const uint32_t *w = p;
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n / 4; i++) h = (h ^ w[i]) * 16777619u, h ^= h >> 13;
  return h;
}
static unsigned long starts, went_on, went_older, went_back, went_shutdown, cold, refused;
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
void (*win_shell_before_write)(uint32_t sector, uint32_t count);

void keep_power_cut(void);
static struct { uint32_t disk, ram; } guest;    // (what the machine knows: its disk's sum, its memory's)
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
static int image_fd = -1;
static DiskUndo *undo;
static int reader(void *user, uint64_t sector, uint8_t *buf, int n) {
  return lseek(image_fd, sector * 512, SEEK_SET) < 0 || read(image_fd, buf, n * 512) != n * 512;
}
int ide_set_undo(IDEIFState *s, int drive, DiskUndo *u) {
  must(drive == 0, "a disk there isn't");
  undo = u;
  if (u) du_reader(u, reader, NULL);
  return 0;
}
int ide_sync(IDEIFState *s, int drive) { return t_fsync(image_fd); }

// ---- the image, and what it was
static uint8_t *now, *disk, *ram, *vram;
// what the image was at the last session's end, and at the last shutdown; more than one if an end was cut off or had an error
typedef struct { uint8_t *was[12]; int n; } Points;
static Points ends, shuts;
static void add_was(Points *p, const uint8_t *was) {
  uint8_t *b = p->was[11];
  for (int i = 11; i > 0; i--) p->was[i] = p->was[i - 1];
  p->was[0] = b;
  memcpy(b, was, BYTES);
  if (p->n < 12) p->n++;
}
static void add(Points *p) { add_was(p, now); }
static int is(const Points *p, const uint8_t *at) {
  for (int i = 0; i < p->n; i++)
    if (!memcmp(p->was[i], at, BYTES)) return 1;
  return 0;
}
static void whole(uint8_t *to) {
  FILE *f = fopen(kImage, "rb");
  if (!f || fread(to, 1, BYTES, f) != BYTES) { printf("keeptest: no image\n"); exit(1); }
  fclose(f);
}
static volatile struct { uint32_t sector, n; } writing;
static void put(uint32_t s, uint32_t n) {   // (recorded before by the caller)
  static uint8_t data[64 * 512];
  for (uint32_t i = 0; i < n * 128; i++) ((uint32_t *)data)[i] = rnd(0);
  lseek(image_fd, s * 512, SEEK_SET);
  writing.sector = s;
  writing.n = n;
  t_write(image_fd, data, n * 512);
  writing.n = 0;
  memcpy(now + s * 512, data, n * 512);
}

int main(void) {
  now = malloc(BYTES); disk = malloc(BYTES);
  for (int i = 0; i < 12; i++) ends.was[i] = malloc(BYTES), shuts.was[i] = malloc(BYTES);
  ram = malloc(RAM); vram = malloc(VRAM);
  FILE *c = fopen("keeptest.cfg", "r");
  long seed = 1, rounds = 200;
  if (c) { fscanf(c, "%ld %ld %d", &seed, &rounds, &talk); fclose(c); }
  rnd_state = seed * 2654435761u | 1;
  for (int i = 0; i < BYTES / 4; i++) ((uint32_t *)now)[i] = rnd(0);
  FILE *f = fopen(kImage, "wb");
  fwrite(now, 1, BYTES, f);
  fclose(f);
  add(&ends);
  add(&shuts);
  const int calm = seed % 3 == 0;   // (these runs: mostly one PC, few cuts, but its files go bad: the older machine's turn)
  static const char *const inis[3] = {"a.pc", "b.pc", "c.pc"};
  static volatile int maybe[3];      // was_off isn't sure: the record began anew, or an error came
  static volatile int resume[3] = {1, 1, 1}, back[3], shut[3], was_off[3], mem[3] = {12, 12, 12};
  static volatile int cut_off;       // the last session was, or may have been
  static volatile int unsure;        // 1: an error or a cut in the end of the last session: it may have been its end, or not
  static volatile int spoiled;       // files were damaged since the last shutdown, or an error left the record void
  static volatile int moving;        // the image may be on its way back
  static volatile int others;
  for (volatile long round = 0; round < rounds; round++) {
    static volatile unsigned long fails_before;
    if (setjmp(power)) {
      if (fails != fails_before) spoiled = 1;
      whole(disk);
      if (writing.n) {
        for (uint32_t s = writing.sector; s < writing.sector + writing.n; s++) memcpy(now + s * 512, disk + s * 512, 512);
        writing.n = 0;
      }
      if (!moving) must(!memcmp(disk, now, BYTES), "the image after a power cut");
      image_fd = -1;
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
    static volatile int damaged_kept;   // (until a session ends well)
    if (!moving && rnd(calm ? 5 : 14) == 0) {   // a file goes bad
      const int which = calm && rnd(8) ? 1 : rnd(4);
      if (which == 0) { damage("disk.img.old", rnd(3) ? 32768 : 0, 1 << 30); spoiled = 1; }
      else { char path[20]; sprintf(path, "%s.kept%lu", inis[which - 1], (unsigned long)rnd(2)); if (rnd(4)) damage(path, 0, rnd(2) ? 4096 : 1 << 30); else remove(path); damaged_kept = 1; }
    }
    if (!moving && rnd(25) == 0) {   // the image is changed by others
      const uint32_t s = rnd(SECTORS);
      clock_now += 7200;
      f = fopen(kImage, "r+b");
      fseek(f, s * 512, SEEK_SET);
      now[s * 512 + rnd(512)] ^= 1;
      fwrite(now + s * 512, 1, 512, f);
      fclose(f);
      image_time = clock_now & ~1;
      others = 1;
    }
    const int me = rnd(calm ? 12 : 3) ? 0 : 1 + rnd(2);
    if (rnd(calm ? 40 : 6) == 0) resume[me] = !resume[me];
    if (rnd(6) == 0) back[me] = !back[me];
    if (rnd(calm ? 25 : 6) == 0) shut[me] = !shut[me];
    if (rnd(calm ? 60 : 12) == 0) mem[me] = mem[me] == 12 ? 14 : 12;
    static PCConfig conf;
    conf = (PCConfig){.mem_size = mem[me] << 20, .vga_mem_size = 1 << 20, .disks = {kImage}, .fdd = {me == 2 ? "floppy.img" : NULL}, .cpu_gen = 5, .fpu = 1};
    static PC pc;
    static IDEIFState ide, ide2;
    pc = (PC){&ide, &ide2, (char *)ram, RAM, (char *)vram, VRAM};
    memset(ram, 0, RAM);
    memset(vram, 0, VRAM);
    memset(&guest, 0, sizeof(guest));
    undo = NULL;
    win_shell_before_write = NULL;
    starts++;
    char why[200] = "";
    const PglueStart how = {.resume = resume[me], .go_back = back[me], .last_shutdown = shut[me]};
    if (talk) printf("%ld: %s resume %d back %d shutdown %d; cut off %d unsure %d spoiled %d moving %d others %d\n", round, inis[me], resume[me], back[me], shut[me], cut_off, unsure, spoiled, moving, others);
    if (others || spoiled) maybe[0] = maybe[1] = maybe[2] = 1;
    const int was_moving = moving, was_cut = cut_off, was_unsure = unsure;
    const int asked = shut[me] && (was_off[me] || maybe[me]), sure_asked = shut[me] && was_off[me] && !maybe[me];
    // (from here on the image may be another one; and if the power goes, whether this was a session is open)
    moving = unsure = maybe[me] = 1;
    if (asked)   // (then the last end may be the shutdown)
      for (int i = 0; i < shuts.n && i < 4; i++) add_was(&ends, shuts.was[i]);
    if (keep_open(&conf, inis[me], why, sizeof(why))) {
      must(fails != failed || spoiled, "a start refused");
      refused++;
      spoiled = 1;   // (its record may be void now, or not)
      if (talk) printf("   refused: %s\n", why);
      whole(disk);
      if (!was_moving) { must(!memcmp(disk, now, BYTES), "the image after a refused start"); moving = 0; }
      continue;
    }
    whole(disk);
    if (was_moving && memcmp(disk, now, BYTES)) {   // (a way back that was finished)
      must(is(&ends, disk) || is(&shuts, disk) || spoiled || damaged_kept, "a way back finished");
      memcpy(now, disk, BYTES);
      add(&ends);
    }
    must(!memcmp(disk, now, BYTES), "the image after keep_open()");
    if (others) { was_off[0] = was_off[1] = was_off[2] = 0; ends.n = shuts.n = 0; add(&ends); add(&shuts); cut_off = 0; }
    image_fd = t_open(kImage, O_RDWR);
    const int r = keep_start(&pc, &how, why, sizeof(why));
    whole(disk);
    if (r < 0) {
      must(fails != failed || spoiled, "a start refused by keep_start()");
      refused++;
      spoiled = 1;   // (its record may be void now, or not)
      if (talk) printf("   refused: %s\n", why);
      t_close(image_fd);
      keep_leave();
      continue;   // (moving: it may be half way)
    }
    moving = 0;
    if (fails != failed) spoiled = 1;
    const int clean = !was_unsure && !spoiled && !was_moving && fails == failed;   // (then it must be exactly so)
    const int wanted = back[me] && (was_cut || was_unsure);
    if (r == 1) {
      // rule 1
      must(guest.disk == hash(disk, BYTES), "a machine goes on with a disk that isn't its own");
      must(guest.ram == (hash(ram, 0xa0000) ^ hash(ram + 0xc0000, RAM - 0xc0000) ^ hash(vram, VRAM)), "a machine goes on with another memory");
      must(resume[me] && me != 2, "a machine goes on that shouldn't");
      went_on++;
    } else {
      for (int i = 0; i < RAM; i += 4096) must(ram[i] == 0 || (i >= 0xa0000 && i < 0xc0000), "a new machine's memory isn't empty");
      cold++;
    }
    if (memcmp(disk, now, BYTES)) {
      // rules 2 and 3
      if (asked && (is(&shuts, disk) || !clean)) went_shutdown++;
      else if (wanted && (is(&ends, disk) || !clean)) went_back++;
      else if (r == 1 && (damaged_kept || fails != failed)) went_older++;
      else must(0, "the disk went back for no reason, or to where it shouldn't");
      must(!clean || !sure_asked || is(&shuts, disk), "back to the last shutdown, and it isn't");
      memcpy(now, disk, BYTES);
      if (clean) ends.n = 0;   // (that is the last end now)
      add(&ends);
    } else if (clean && !others) {
      if (sure_asked) must(is(&shuts, now), "it didn't go back to the last shutdown");
      else if (wanted && !asked) must(is(&ends, now), "it didn't go back to the last session's end");
      if (sure_asked) ends.n = 0, add(&ends);
    }
    if (sure_asked && clean) must(r == 0, "a machine goes on after the way back to the last shutdown");
    was_off[me] = !shut[me];
    maybe[me] = fails != failed || spoiled;
    others = 0;
    if (talk) printf("   %s\n", r == 1 ? "goes on" : "starts");
    cut_off = 1;
    unsure = fails != failed;
    if (r == 0) {   // win_shell()
      keep_changing();
      if (rnd(4) == 0) {
        const uint32_t s = rnd(SECTORS);
        if (win_shell_before_write) win_shell_before_write(s, 1);
        put(s, 1);
      }
      t_fsync(image_fd);
      keep_changed();
    }
    if (rnd(20) == 0) {   // (the start fails after all)
      t_close(image_fd);
      keep_leave();
      unsure = 1;
      continue;
    }
    if (keep_attach(why, sizeof(why))) must(0, "keep_attach()");
    for (int k = rnd(30); k > 0; k--) {
      const uint32_t n = 1 + rnd(rnd(4) ? 16 : 64), s = rnd(SECTORS - n);
      if (undo && du_before_write(undo, s, n)) continue;
      put(s, n);
    }
    // its end
    for (int i = 0; i < RAM; i += 4096) if (i < 0xa0000 || i >= 0xc0000) *(uint32_t *)(ram + i) = rnd(0);
    *(uint32_t *)vram = rnd(0);
    guest.disk = hash(now, BYTES);
    guest.ram = hash(ram, 0xa0000) ^ hash(ram + 0xc0000, RAM - 0xc0000) ^ hash(vram, VRAM);
    static uint8_t core[PGLUE_KEEP_BYTES];
    const PglueEnd end = rnd(6) == 0 ? PGLUE_SHUT_DOWN : resume[me] ? PGLUE_KEEP : PGLUE_DROP;
    unsure = 1;   // (while it ends)
    add(&ends);
    if (end == PGLUE_SHUT_DOWN) add(&shuts);
    const int e = keep_end(end, core);
    t_close(image_fd);
    if (fails == failed) {
      damaged_kept = 0;
      ends.n = 1;
      if (end == PGLUE_SHUT_DOWN) shuts.n = 1, spoiled = 0;
    }
    unsure = fails != failed;
    if (unsure) spoiled = 1;
    cut_off = 0;
    if (talk) printf("   ended: %s, %d\n", end == PGLUE_SHUT_DOWN ? "shut down" : end == PGLUE_KEEP ? "kept" : "dropped", e);
    must(e == 0 || fails != failed || me == 2 || !undo, "it can't be kept");
    cut = -1;
  }
  printf("keeptest: seed %ld fine: %lu starts: %lu went on, %lu from the beginning, %lu refused; the disk back: %lu a session, %lu to a "
         "shutdown, %lu with an older machine; %lu power cuts, %lu errors\n", seed, starts, went_on, cold, refused, went_back, went_shutdown, went_older, cuts, fails);
  return 0;
}
