/* SNES drawing on both cores (snes_r1.h): the emulation's side. Each frame
 * the lines above the split are recorded where snes9x would draw them; the
 * records go through a ring to the renderer's second instance (r1_play.c),
 * on the host's worker or, in the test mode, at the end of each frame on
 * this thread.
 *
 * Mode 2: the records are drawn in order, one step at a time (a record, or a
 * strip of a flush's lines), by whoever holds the drawing's lock: the worker,
 * whenever there is something to draw, or the emulation's thread when the
 * other core is two frames behind (snes_r1_frame_begin), the ring is full, a
 * frame turns hi-res, or a state is loaded. The worker lets go between steps
 * once the emulation's thread asks for the lock (`helper`). A frame the
 * other core has not finished when the emulation's has is shown by the
 * drawing (an R1_PRESENT record after its last lines), in order. */
#include <string.h>

#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "gfx.h"
#include "display.h"
#include "apu_blargg.h"

#include "snes_r1.h"
#include "snes_r1_rec.h"

extern SLineData LineData[240]; /* (globals.c) */
extern SLineMatrixData LineMatrixData[240];

int snes_r1_on;
int snes_r1_split;
uint64_t snes_r1_vram_blocks = ~0ull;

#define RING_BYTES (1u << 20) /* several frames of the busiest games seen (Yoshi's Island: ~60 KB at its usual split) */
#define RING_MASK (RING_BYTES - 1)
static uint8_t* ring;
static uint32_t ring_w, ring_r; /* bytes; the emulation's / the drawing's (published) */
static int r1_mode;
static int r1_stop;  /* (atomics only) */
static int helper;   /* the emulation's thread wants the lock (atomics only) */
static int sleeping; /* the worker waits for records (atomics only) */
static int32_t play_line = -1; /* the line the flush being drawn continues at (-1: none begun) */
static uint32_t host_frame;     /* the host's frames begun (snes_r1_frame_begin) */
/* (snes_r1_frame_begin needs the newest at least `screens` frames old: up to
 * screens - 1 newer ones come first) */
#define DEFERRED_KEEP 8
static uint32_t deferred[DEFERRED_KEEP]; /* the last host frames shown by the drawing (R1_PRESENT), newest first */
static int screens;                      /* the frame buffers the host's frames rotate through */
static uint32_t presented_last; /* the last of those shown so far (atomics only) */
static uint32_t frame_count;   /* (mode 1's split) */
static uint32_t help_lines;    /* the other core's lines the emulation's thread drew (the controller's measure) */
static int split_frames;        /* frames split in this host frame */
static int32_t inflight_split;  /* the highest split of the frames the other core may still be drawing */
static uint32_t drawn_w;        /* the ring's write position at the end of the last frame drawn */
static SnesR1Stats stats;
uint64_t r1_play_vram_us; /* (r1_play.c) */

/* The split: the first lines of each frame, up to SPLIT_MAX (the screen's
 * height at most). A frame the other core finished before the emulation's
 * thread moves it SPLIT_UP lines down; one it had not leaves it, unless an
 * earlier frame is not shown yet either: SPLIT_DOWN lines up. When it is so
 * far behind that the emulation's thread draws the rest (snes_r1_frame_begin),
 * the split moves up by the lines that took (SPLIT_DOWN to SPLIT_DOWN_MAX). */
#define SPLIT_START 64
#define SPLIT_MAX 240
#define SPLIT_UP 2
#define SPLIT_DOWN 4
#define SPLIT_DOWN_MAX 16
static int32_t split_next = SPLIT_START;
/* once the other core had no lines to keep, it gets none for this many
 * frames (nothing recorded, the APU's polling as without it), then a strip
 * again */
#define SPLIT_REST 30
static uint32_t split_rest;

/* The APU's worker shares the other core with the drawing, above it: in
 * split frames it polls briefly between commands before it blocks (a port
 * read then waits for it to wake, a few us) rather than for ~0.1 ms, which
 * would leave the drawing little of that core (Yoshi's Island: half of
 * it). */
#define APU_SPIN_SPLIT 100
static int apu_spin_split; /* (the emulation's thread) */
static void apu_spin(int split)
{
   if (split != apu_spin_split)
   {
      apu_spin_split = split;
      S9xAPUAsyncSpin(split ? APU_SPIN_SPLIT : APU_SPIN_DEFAULT);
   }
}

/* Changes the drawing has to know of (IPPU.OBJChanged, PPU.RecomputeClipWindows,
 * IPPU.DirectColourMapsNeedRebuild): the emulation sets them, and both the
 * records and its own drawing / sprite set-up take them. In a split frame
 * they are kept clear and each change goes to both sides (collect); the
 * emulation's side gets its own back around its drawing (snes_r1_draw_begin
 * / _end), and what that leaves goes back to its side only. In other frames
 * (not split, not drawn) the emulation's side has them throughout
 * (here_open); the other core sets everything up again at the next start. */
static uint32_t pending_other, pending_here;
static int here_open = 1;
static void collect(void)
{
   uint32_t f = 0;
   if (IPPU.OBJChanged)
      f |= R1F_OBJ;
   if (PPU.RecomputeClipWindows)
      f |= R1F_CLIP;
   if (IPPU.DirectColourMapsNeedRebuild)
      f |= R1F_DCM;
   pending_other |= f;
   pending_here |= f;
   IPPU.OBJChanged = false;
   PPU.RecomputeClipWindows = false;
   IPPU.DirectColourMapsNeedRebuild = false;
}

static void open_here(void)
{
   collect();
   IPPU.OBJChanged = (pending_here & R1F_OBJ) != 0;
   PPU.RecomputeClipWindows = (pending_here & R1F_CLIP) != 0;
   IPPU.DirectColourMapsNeedRebuild = (pending_here & R1F_DCM) != 0;
   pending_here = 0;
   here_open = 1;
}

static void close_here(void)
{
   if (IPPU.OBJChanged)
      pending_here |= R1F_OBJ;
   if (PPU.RecomputeClipWindows)
      pending_here |= R1F_CLIP;
   if (IPPU.DirectColourMapsNeedRebuild)
      pending_here |= R1F_DCM;
   IPPU.OBJChanged = false;
   PPU.RecomputeClipWindows = false;
   IPPU.DirectColourMapsNeedRebuild = false;
   here_open = 0;
}

void snes_r1_draw_begin(void)
{
   open_here();
}

void snes_r1_draw_end(void)
{
   close_here();
}

static void play_pending(void);
static void help(uint32_t room);

/* room for n bytes at the ring's write position, contiguous */
static uint8_t* reserve(uint32_t n)
{
   stats.bytes += n;
   uint32_t pos = ring_w & RING_MASK;
   if (pos + n > RING_BYTES)
   {
      /* to the end: a wrap marker, then from the start */
      const uint32_t skip = RING_BYTES - pos;
      while (ring_w + skip + n - __atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) > RING_BYTES)
      {
         if (r1_mode == 1)
            play_pending();
         else
            help(skip + n); /* (drawing meanwhile) */
      }
      R1Rec* wrap = (R1Rec*)(ring + pos);
      wrap->type = R1_WRAP;
      wrap->bytes = skip;
      __atomic_store_n(&ring_w, ring_w + skip, __ATOMIC_RELEASE);
      pos = 0;
   }
   while (ring_w + n - __atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) > RING_BYTES)
   {
      if (r1_mode == 1)
         play_pending();
      else
         help(n);
   }
   return ring + pos;
}

static void publish(uint32_t n)
{
   __atomic_store_n(&ring_w, ring_w + n, __ATOMIC_RELEASE);
   if (r1_mode == 2)
   {
      /* pairs with the worker's sleeping store / ring load */
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      if (__atomic_load_n(&sleeping, __ATOMIC_RELAXED))
         snes_host_r1_wake();
   }
}

/* what the drawing has of the palette and the sprite table: a record
 * carries them only when they changed */
static uint16_t sent_cgdata[256];
static const uint8_t* sent_xb;
static uint8_t sent_oam[512 + 32];
static int sent_valid;

#define R1_REGS_BYTES R1_ALIGN(r1_regs_size)

static uint32_t popcount64(uint64_t x)
{
   uint32_t n = 0;
   for (; x; x &= x - 1)
      n++;
   return n;
}

/* a record: the header, the PPU's registers, the palette and the sprite
 * table if they changed, then for a flush the lines and the VRAM blocks
 * written since the last one */
static void record(uint32_t type, int32_t prev, int32_t cur)
{
   const bool palette = !sent_valid || IPPU.XB != sent_xb || memcmp(PPU.CGDATA, sent_cgdata, sizeof sent_cgdata);
   const bool oam = !sent_valid || memcmp(PPU.OAMData, sent_oam, sizeof sent_oam);
   const uint32_t lines = type == R1_FLUSH ? (uint32_t)(cur - prev) : 0;
   const uint64_t blocks = snes_r1_vram_blocks; /* (a start's: what the last frame's end / V-blank wrote) */
   const uint32_t ld = lines * sizeof(SLineData), lm = lines * sizeof(SLineMatrixData);
   const uint32_t bytes = R1_ALIGN(sizeof(R1Rec) + R1_REGS_BYTES + (palette ? sizeof(R1Palette) : 0) +
                                   (oam ? sizeof(R1Oam) : 0) + ld + lm + popcount64(blocks) * 1024u);
   R1Rec* h = (R1Rec*)reserve(bytes);
   collect();
   h->type = type;
   h->bytes = bytes;
   h->prev = prev;
   h->cur = cur;
   h->flags = pending_other;
   pending_other = 0;
   h->vram_blocks_lo = (uint32_t)blocks;
   h->vram_blocks_hi = (uint32_t)(blocks >> 32);
   h->xb = IPPU.XB;
   h->screen = GFX.Screen;
   h->sub_screen = GFX.SubScreen;
   h->zbuffer = GFX.ZBuffer;
   h->sub_zbuffer = GFX.SubZBuffer;
   memcpy(h->regs, Memory.FillRAM + 0x2100, sizeof h->regs);
   if (IPPU.Interlace)
      h->flags |= R1F_INTERLACE;
   uint8_t* p = (uint8_t*)(h + 1);
   r1_regs_pack(p, &PPU);
   p += R1_REGS_BYTES;
   if (palette)
   {
      h->flags |= R1F_PALETTE;
      memcpy(p + offsetof(R1Palette, cgdata), PPU.CGDATA, sizeof PPU.CGDATA);
      memcpy(p + offsetof(R1Palette, colors), IPPU.ScreenColors, sizeof IPPU.ScreenColors);
      p += sizeof(R1Palette);
      memcpy(sent_cgdata, PPU.CGDATA, sizeof sent_cgdata);
      sent_xb = IPPU.XB;
   }
   if (oam)
   {
      h->flags |= R1F_OAM;
      memcpy(p + offsetof(R1Oam, obj), PPU.OBJ, sizeof PPU.OBJ);
      memcpy(p + offsetof(R1Oam, oam), PPU.OAMData, sizeof PPU.OAMData);
      p += sizeof(R1Oam);
      memcpy(sent_oam, PPU.OAMData, sizeof sent_oam);
   }
   sent_valid = 1;
   memcpy(p, LineData + prev, ld);
   memcpy(p + ld, LineMatrixData + prev, lm);
   p += ld + lm;
   for (uint64_t b = blocks; b; b &= b - 1)
   {
      const uint32_t i = (uint32_t)__builtin_ctzll(b);
      memcpy(p, Memory.VRAM + i * 1024u, 1024u);
      p += 1024u;
   }
   if (blocks)
      stats.vram_copies++;
   snes_r1_vram_blocks = 0;
   publish(bytes);
}

/* A frame to be drawn with the split at `split` (0: all here): its lines
 * below the split must not be ones the other core may still be drawing for
 * an earlier frame (the sub-screen and depth buffers are one for all
 * frames; two SNES frames in one host frame share the screen too). While it
 * may, the split does not move up past what it has; a frame not split
 * waits for it. Returns the frame's split. */
static bool ring_empty(void);
static int32_t settle(int32_t split)
{
   if (split < inflight_split && !ring_empty())
   {
      if (split > 0)
         split = inflight_split;
      else if (r1_mode == 1)
         play_pending();
      else
         help(0);
   }
   if (ring_empty())
      inflight_split = split;
   else if (split > inflight_split)
      inflight_split = split;
   return split;
}

/* a frame whose drawing rescales what is drawn (snes9x's S9xUpdateScreenLines
 * goes through all the lines so far): not split */
static bool whole_frame(void)
{
   return PPU.BGMode == 5 || PPU.BGMode == 6 || IPPU.Interlace || IPPU.DoubleHeightPixels || IPPU.DoubleWidthPixels;
}

void snes_r1_frame_start(void)
{
   if (!snes_r1_on)
      return;
   snes_r1_split = 0;
   if (!IPPU.RenderThisFrame || whole_frame())
   {
      /* (not split: the emulation's own drawing / sprite set-up has the
       * changes throughout) */
      if (IPPU.RenderThisFrame)
         settle(0);
      if (!here_open)
         open_here();
      return;
   }
   int32_t split = r1_mode == 1 ? (int32_t)((frame_count++ * 37u) % (SPLIT_MAX + 1)) : split_next;
   if (split > PPU.ScreenHeight)
      split = PPU.ScreenHeight;
   if (split <= 0)
   {
      /* (the other core had nothing of this frame: after a rest it tries a
       * strip again) */
      if (r1_mode == 2 && split_rest++ >= SPLIT_REST)
      {
         split_rest = 0;
         split_next = SPLIT_UP;
      }
      if (split_rest > 1) /* (resting) */
         apu_spin(0);
      settle(0);
      if (!here_open)
         open_here();
      return;
   }
   if (r1_mode == 2)
      apu_spin(1);
   split = settle(split);
   if (split > PPU.ScreenHeight)
      split = PPU.ScreenHeight;
   /* (what the emulation's side had: changes for both now) */
   collect();
   here_open = 0;
   snes_r1_split = split;
   split_frames++;
   stats.frames++;
   stats.split_lines += (uint64_t)split;
   record(R1_START, 0, split);
}

bool snes_r1_flush(void)
{
   if (whole_frame())
   {
      /* the other core's lines first (of any frame): what is drawn next
       * rescales the lines drawn so far; the rest of the frame is the
       * emulation's */
      snes_r1_split = 0;
      snes_r1_drain();
      inflight_split = 0;
      open_here();
      return false;
   }
   const int32_t prev = IPPU.PreviousLine;
   if (prev >= snes_r1_split)
      return true;
   const int32_t cur = IPPU.CurrentLine < snes_r1_split ? IPPU.CurrentLine : snes_r1_split;
   stats.flushes++;
   record(R1_FLUSH, prev, cur);
   return true;
}

void snes_r1_frame_end(void)
{
   /* (nothing to record: the next frame's start carries what changed below
    * the split) */
   snes_r1_split = 0;
   drawn_w = ring_w;
}

/* the drawing's side: a step of the oldest record not drawn yet; false when
 * there is none (mode 2: with the drawing's lock held) */
static bool play_step(void)
{
   const uint32_t r = ring_r;
   if (r == __atomic_load_n(&ring_w, __ATOMIC_ACQUIRE))
      return false;
   const R1Rec* h = (const R1Rec*)(ring + (r & RING_MASK));
   const uint32_t type = h->type, bytes = h->bytes;
   const uint64_t t0 = snes_host_r1_time_us();
   if (type == R1_FLUSH)
   {
      const int32_t from = play_line < 0 ? h->prev : play_line;
      play_line = snes_r1_play_lines(h, from);
      /* (acquire: help_lines = 0 before helper = 1 is seen here) */
      if (__atomic_load_n(&helper, __ATOMIC_ACQUIRE))
         help_lines += (uint32_t)(play_line - from);
      const bool done = play_line >= h->cur;
      stats.draw_us += snes_host_r1_time_us() - t0;
      if (!done)
         return true;
      play_line = -1;
   }
   else if (type == R1_PRESENT)
   {
      /* the frame is complete: the lines below its split were drawn before
       * this was recorded, those above it just now */
      snes_host_r1_present(h->screen, h->width, h->height, h->pitch);
      __atomic_store_n(&presented_last, h->frame, __ATOMIC_RELEASE);
   }
   else if (type != R1_WRAP)
   {
      snes_r1_play(h);
      stats.draw_us += snes_host_r1_time_us() - t0;
   }
   /* (the record's room is the emulation's again) */
   __atomic_store_n(&ring_r, r + bytes, __ATOMIC_RELEASE);
   return true;
}

/* mode 1: every record published so far */
static void play_pending(void)
{
   while (play_step())
      ;
}

static bool ring_room(uint32_t room)
{
   return ring_w + room - __atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) <= RING_BYTES;
}

/* the emulation's thread draws (mode 2): until nothing is left or (room > 0)
 * the ring has `room` bytes */
static void help(uint32_t room)
{
   if (__atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) == __atomic_load_n(&ring_w, __ATOMIC_ACQUIRE))
      return;
   __atomic_store_n(&helper, 1, __ATOMIC_RELEASE);
   snes_host_r1_lock(); /* (the worker finishes its step) */
   uint64_t now = snes_host_r1_time_us();
   while (!(room && ring_room(room)))
   {
      if (!play_step())
         break;
      const uint64_t t = snes_host_r1_time_us();
      stats.help_us += t - now;
      now = t;
   }
   snes_host_r1_unlock();
   __atomic_store_n(&helper, 0, __ATOMIC_RELEASE);
   snes_host_r1_wake(); /* (the worker: what is left is its own again) */
}

static bool ring_empty(void)
{
   return __atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) == __atomic_load_n(&ring_w, __ATOMIC_ACQUIRE);
}

static void split_down(uint32_t lines)
{
   /* (a frame the other core fell far behind on, e.g. a scene change or a
    * state load, moves the split up only so far) */
   if (lines > SPLIT_DOWN_MAX)
      lines = SPLIT_DOWN_MAX;
   split_next -= lines > SPLIT_DOWN ? (int32_t)lines : SPLIT_DOWN;
   if (split_next < 0)
      split_next = 0;
}

static void split_up(int32_t lines)
{
   split_next += lines;
   if (split_next > SPLIT_MAX)
      split_next = SPLIT_MAX;
}

void snes_r1_frame_begin(void)
{
   if (!snes_r1_on)
      return;
   host_frame++;
   if (r1_mode != 2)
      return;
   /* the buffer this frame draws into was the one `screens` frames ago's:
    * if that frame (or an older one) is still to be shown, the other core is
    * that far behind; what it has not drawn is drawn here (and shown) first
    * (they are shown in order) */
   uint32_t older = 0;
   for (int i = 0; i < DEFERRED_KEEP && !older; i++)
      if (deferred[i] && deferred[i] + (uint32_t)screens <= host_frame)
         older = deferred[i];
   if (older && (int32_t)(__atomic_load_n(&presented_last, __ATOMIC_ACQUIRE) - older) < 0)
   {
      const uint64_t t0 = snes_host_r1_time_us();
      help_lines = 0;
      help(0);
      stats.helped_frames++;
      stats.finish_us += snes_host_r1_time_us() - t0;
      split_down(help_lines);
   }
}

bool snes_r1_finish(bool drawn)
{
   if (!snes_r1_on || !drawn)
      return true;
   if (r1_mode == 1)
   {
      play_pending();
      return true;
   }
   /* (a record after the frame's end can only be the next frame's start: a
    * host frame can end past it) */
   if ((int32_t)(__atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) - drawn_w) >= 0)
   {
      /* the other core is done: shown here, and it gets more of the next */
      if (split_frames)
         split_up(SPLIT_UP);
      split_frames = 0;
      return true;
   }
   /* shown once the other core has drawn its lines: it is behind by this
    * frame now; more than that (an earlier frame not shown yet either,
    * skipped frames between or not), it gets less of the next */
   if (deferred[0] && (int32_t)(__atomic_load_n(&presented_last, __ATOMIC_ACQUIRE) - deferred[0]) < 0)
      split_down(0);
   split_frames = 0;
   R1Rec* h = (R1Rec*)reserve(R1_ALIGN(sizeof(R1Rec)));
   h->type = R1_PRESENT;
   h->bytes = R1_ALIGN(sizeof(R1Rec));
   h->frame = host_frame;
   h->screen = GFX.Screen;
   h->width = IPPU.RenderedScreenWidth;
   h->height = IPPU.RenderedScreenHeight;
   h->pitch = GFX.Pitch;
   memmove(deferred + 1, deferred, (DEFERRED_KEEP - 1) * sizeof deferred[0]);
   deferred[0] = host_frame;
   publish(R1_ALIGN(sizeof(R1Rec)));
   stats.deferred_frames++;
   return false;
}

void snes_r1_worker_run(void)
{
   while (!__atomic_load_n(&r1_stop, __ATOMIC_ACQUIRE))
   {
      __atomic_store_n(&sleeping, 1, __ATOMIC_RELAXED);
      __atomic_thread_fence(__ATOMIC_SEQ_CST); /* (see publish) */
      if (__atomic_load_n(&helper, __ATOMIC_ACQUIRE) ||
          __atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) == __atomic_load_n(&ring_w, __ATOMIC_ACQUIRE))
      {
         snes_host_r1_wait(); /* until woken (or a little while) */
         continue;
      }
      __atomic_store_n(&sleeping, 0, __ATOMIC_RELAXED);
      snes_host_r1_lock();
      while (!__atomic_load_n(&helper, __ATOMIC_ACQUIRE) && play_step())
         ;
      snes_host_r1_unlock();
   }
}

void snes_r1_stats(SnesR1Stats* out)
{
   /* (the worker's steps add to them under the lock) */
   if (r1_mode == 2)
      snes_host_r1_lock();
   *out = stats;
   out->vram_us = r1_play_vram_us;
   if (r1_mode == 2)
      snes_host_r1_unlock();
}

void snes_r1_drain(void)
{
   if (!snes_r1_on)
      return;
   if (r1_mode == 1)
      play_pending();
   else
      help(0);
}

void snes_r1_resync(void)
{
   snes_r1_vram_blocks = ~0ull;
   sent_valid = 0;
   pending_other |= R1F_OBJ | R1F_CLIP | R1F_DCM;
}

bool snes_r1_init(int mode, int32_t frames_per_second, int screen_buffers)
{
   snes_r1_on = 0;
   snes_r1_split = 0;
   r1_mode = 0;
   if (mode != 1 && mode != 2)
      return false;
   ring = (uint8_t*)snes_host_r1_alloc(RING_BYTES);
   if (!ring)
      return false;
   ring_w = ring_r = 0;
   screens = screen_buffers < 2 ? 2 : screen_buffers > DEFERRED_KEEP ? DEFERRED_KEEP : screen_buffers;
   memset(&stats, 0, sizeof stats);
   r1_play_vram_us = 0;
   play_line = -1;
   frame_count = 0;
   host_frame = 0;
   memset(deferred, 0, sizeof deferred);
   __atomic_store_n(&presented_last, 0, __ATOMIC_RELEASE);
   split_frames = 0;
   inflight_split = 0;
   drawn_w = 0;
   split_next = SPLIT_START;
   split_rest = 0;
   apu_spin_split = 0;
   pending_other = pending_here = 0;
   here_open = 1;
   __atomic_store_n(&helper, 0, __ATOMIC_RELEASE);
   __atomic_store_n(&sleeping, 0, __ATOMIC_RELEASE);
   __atomic_store_n(&r1_stop, 0, __ATOMIC_RELEASE);
   if (!snes_r1_play_init(frames_per_second))
   {
      snes_host_r1_free(ring);
      ring = NULL;
      return false;
   }
   r1_mode = mode;
   if (mode == 2 && !snes_host_r1_thread_start())
      r1_mode = 1; /* no worker: drawn at the end of each frame */
   snes_r1_resync();
   snes_r1_on = 1;
   return true;
}

void snes_r1_deinit(void)
{
   if (!r1_mode)
      return;
   snes_r1_drain();
   if (r1_mode == 2)
   {
      __atomic_store_n(&r1_stop, 1, __ATOMIC_RELEASE);
      snes_host_r1_wake();
      snes_host_r1_thread_join();
   }
   /* (the emulation draws everything itself again: what the records took
    * goes back to it) */
   open_here();
   apu_spin(0);
   snes_r1_on = 0;
   snes_r1_split = 0;
   r1_mode = 0;
   snes_r1_play_deinit();
   snes_host_r1_free(ring);
   ring = NULL;
}
