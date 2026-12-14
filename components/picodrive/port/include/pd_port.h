#pragma once

// PicoDrive front end: run a Mega Drive / 32X cartridge a frame at a time,
// rendering RGB565 into a caller-owned frame (plain C, so the same glue builds
// for the board and for a host test)

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PD_MAX_WIDTH 320
#define PD_MAX_HEIGHT 240

// pad bits (PicoDrive's): MXYZ SACB RLDU
enum {
  PD_UP = 1 << 0, PD_DOWN = 1 << 1, PD_LEFT = 1 << 2, PD_RIGHT = 1 << 3,
  PD_B = 1 << 4, PD_C = 1 << 5, PD_A = 1 << 6, PD_START = 1 << 7,
  PD_Z = 1 << 8, PD_Y = 1 << 9, PD_X = 1 << 10, PD_MODE = 1 << 11,
};

/// a frame's worth of interleaved stereo samples
typedef void (*pd_audio_cb)(const int16_t *stereo, int frames);

int pd_init(int sound_rate, pd_audio_cb audio);
/// load a cartridge from a file (PicoDrive keeps its own copy of the ROM)
int pd_load(const char *path);
int pd_is_32x(void);
int pd_is_pal(void);
/// emulate one frame; `frame` (PD_MAX_WIDTH pixels per row) receives the
/// picture, or nullptr to skip drawing it (sound and timing still run)
void pd_run_frame(uint16_t pad, uint16_t *frame);
/// the picture size of the frames drawn now
void pd_video_size(int *width, int *height);
void pd_reset(void);
/// save (save != 0) or load a state file; 0 on success
int pd_state(const char *path, int save);
void pd_deinit(void);
/// (profile builds) the recompiler's blocks and the SH-2s' memory, to files
void pd_dump_debug(void);

/// The SH-2s on a thread of the platform's (another core): pd_par_start()
/// once the 32X is running (from the emulation thread, between frames),
/// pd_par_stop() before anything that isn't a frame (states, reset, exit).
/// The platform's thread calls pd_par_work() (non-zero when it ran the
/// SH-2s), pd_par_pending() says whether work was posted, and the platform
/// implements pd_par_kick() to wake its thread.
int pd_par_available(void);
void pd_par_start(void);
void pd_par_stop(void);
int pd_par_work(void);
int pd_par_pending(void);
void pd_par_kick(void);
/// How far (scanlines) the SH-2 thread may run ahead of the 68000; 0 for the
/// default (2 lines). More is faster where the 68000 side has long work at a
/// time (the frame's end), but the 68000's writes and the vblank then reach
/// the SH-2s up to that late: games with tight handshakes may misbehave.
void pd_par_set_ahead(int lines);

#ifdef __cplusplus
}
#endif
