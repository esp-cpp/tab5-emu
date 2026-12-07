// SNES drawing on both cores ("r1").
//
// snes9x draws the lines since the last PPU change at each S9xUpdateScreen
// (a flush). Each frame is split at a line: the emulation's thread (core 0)
// draws the lines below it as before, and for the lines above it records
// what the drawing reads -- the PPU registers, palette and sprite table when
// they changed, the lines' scroll / mode 7 values, the VRAM written -- for a
// second instance of the renderer (gfx.c / tile.c / clip.c compiled again
// with its own state, r1_*.c), which draws them into the same frame buffer on
// another core meanwhile. At the end of the frame the emulation's thread
// draws what the other core has not got to yet, and moves the split for the
// next frame so the other core finishes just before it. The pixels are the
// same; the emulation keeps its own PPU for everything the game reads.
//
// Hi-res and interlaced frames are not split (their drawing rescales the
// lines drawn so far): one that turns so mid-frame waits for the other core
// to finish its lines, then draws the rest itself.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- the emulation's side (snes_r1_rec.c) ----
extern int snes_r1_on;               // the split is in use (snes_r1_init)
extern int snes_r1_split;            // this frame: lines [0, split) are the other core's (0: none)
extern uint64_t snes_r1_vram_blocks; // the 1 KB blocks of VRAM written since the last record
// (from gfx.c) S9xStartScreenRefresh, every frame: picks the frame's split
// and records its start
void snes_r1_frame_start(void);
// S9xUpdateScreen in a split frame: records the range's lines above the
// split, if any; false if the frame turned hi-res / interlaced (the other
// core's lines are drawn by now, the split is over, the caller draws the
// whole range)
bool snes_r1_flush(void);
// S9xUpdateScreen in a split frame, around the emulation's own drawing of
// the lines below the split: it gets back the changes (sprites, clip
// windows, direct colour) the records took
void snes_r1_draw_begin(void);
void snes_r1_draw_end(void);
// S9xEndScreenRefresh of a drawn frame
void snes_r1_frame_end(void);
// the start of the host's frame, before its buffer is drawn into (the one
// `screens` frames ago drew into): if that frame is still to be shown, it
// is completed and shown first
void snes_r1_frame_begin(void);
// the end of the host's frame (snes_glue_run_frame), `drawn` if it drew one:
// true if it is complete (the host shows it now), false if the other core is
// still drawing its lines (the drawing shows it, snes_host_r1_present)
bool snes_r1_finish(bool drawn);

// mode: 1 = the other core's lines are drawn on the emulation's thread at the
// end of each frame, at a split that changes every frame (a test of the
// records), 2 = on the host's worker (snes_host_r1_*). `screens`: the frame
// buffers the host's frames rotate through. Called by the glue after
// S9xInitGFX; false: off.
bool snes_r1_init(int mode, int32_t frames_per_second, int screens);
void snes_r1_deinit(void);
// the emulation's state was replaced (a state load, a reset): the next
// record carries everything again
void snes_r1_resync(void);
// waits until everything recorded so far is drawn (state loads, exit),
// drawing on this thread meanwhile
void snes_r1_drain(void);
// telemetry since init: the drawing's time for the other core's lines
// (help_us: the part the emulation's thread drew; finish_us: its time
// completing frames the other core was too far behind on, waiting included),
// VRAM intake, records' bytes, frames split and the lines above their
// splits, frames the drawing showed
typedef struct {
   uint64_t draw_us, vram_us, help_us, finish_us, bytes, split_lines;
   uint32_t frames, flushes, vram_copies, helped_frames, deferred_frames;
} SnesR1Stats;
void snes_r1_stats(SnesR1Stats *out);
uint64_t snes_host_r1_time_us(void);

// ---- the drawing side (r1_play.c, the second instance) ----
// one record, in the order they were made
void snes_r1_play(const void *record);
// a step of an R1_FLUSH record from line `from` (its first step: the
// record's first line); returns the line its next step starts at, the
// record's last + 1 once it is drawn
int32_t snes_r1_play_lines(const void *record, int32_t from);
bool snes_r1_play_init(int32_t frames_per_second);
void snes_r1_play_deinit(void);

// ---- the host ----
// a frame the drawing completed (on its thread, or the emulation's): show
// it; it stays valid until the next call returns
void snes_host_r1_present(const uint8_t *screen, int width, int height, int pitch);
// mode 2: start the worker (it calls snes_r1_worker_run until it returns),
// wake it (records queued, the lock free again), the worker's wait (until
// woken, or a little while), join it
bool snes_host_r1_thread_start(void);
void snes_host_r1_wake(void);
void snes_host_r1_wait(void);
void snes_host_r1_thread_join(void);
// the drawing's lock (mode 2): whoever draws the other core's lines holds
// it, the worker or the emulation's thread. With priority inheritance where
// the threads have priorities: the emulation's thread waiting for it lifts a
// worker that holds it over what would otherwise keep it from letting go.
void snes_host_r1_lock(void);
void snes_host_r1_unlock(void);
// the worker's loop: draws records as they come, returns once stopped
void snes_r1_worker_run(void);
// working memory (PSRAM on the board) and the strip depth buffer (internal)
void *snes_host_r1_alloc(size_t bytes);
void *snes_host_r1_alloc_fast(size_t bytes);
void snes_host_r1_free(void *p);

#ifdef __cplusplus
}
#endif
