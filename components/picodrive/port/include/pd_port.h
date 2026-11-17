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

#ifdef __cplusplus
}
#endif
