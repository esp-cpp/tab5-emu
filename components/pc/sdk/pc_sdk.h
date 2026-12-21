// The PC core's two halves: pc_glue.c is tiny386's platform layer (C: its
// headers are C), pc_core.cpp the emulator-SDK side (C++). This is what they
// call of each other.
#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---------------------------------------------------------------------------
// pc_core.cpp, for the glue (and, through the build's defines, all of
// tiny386: its malloc, free, strdup, fopen and fclose are these)
// ---------------------------------------------------------------------------

/// The console (error: the firmware's error level)
void psdk_print(int error, const char *fmt, ...);
/// Microseconds since boot (wrapping at 32 bits, as tiny386 counts)
uint32_t psdk_uticks(void);

/// The machine's heap: the firmware's PSRAM, each block remembered, so that
/// what tiny386 never frees (it has no teardown) goes with the game
void *psdk_malloc(size_t bytes);
void *psdk_calloc(size_t count, size_t bytes);
void *psdk_realloc(void *p, size_t bytes);
void psdk_free(void *p);
char *psdk_strdup(const char *s);
/// Its files (disk images, ROMs), all closed when the game ends
FILE *psdk_fopen(const char *path, const char *mode);
int psdk_fclose(FILE *f);

// ---------------------------------------------------------------------------
// pc_glue.c, for the SDK side
// ---------------------------------------------------------------------------

/// The machine of the ini file at `ini_path` (tiny386's format; paths in it
/// relative to its folder), its RAM and VGA RAM in `memory`: 0, or -1 with
/// pglue_error() saying why. width / height: its frame buffer's (the ini's
/// [display], at most the given ones)
int pglue_init(const char *ini_path, void *memory, size_t bytes, int *width, int *height);
const char *pglue_error(void);
/// The frame buffer the VGA draws (RGB565, width x height)
uint16_t *pglue_frame_buffer(void);
/// Run the CPU a while (pc_step: 512 instructions, the devices between)
void pglue_step(void);
/// Reset the machine (at its next step)
void pglue_reset(void);
/// The VGA's retrace, and a frame drawn into the frame buffer at its end:
/// 1 when one was
int pglue_vga_step(void);
/// Where in the frame buffer the VGA last drew the guest's picture (its mode's
/// size, centred; the border around it is black)
void pglue_picture(int *x, int *y, int *w, int *h);
/// `frames` of 44.1 kHz 16-bit stereo, what the sound devices play
void pglue_audio(int16_t *stereo, int frames);
/// A key (Linux's input key codes, as tiny386 takes them) and the PS/2
/// mouse (dy positive down; buttons bit 0 left, 1 right, 2 middle). On the
/// machine's task.
void pglue_key(int keycode, int down);
void pglue_mouse(int dx, int dy, int dz, int buttons);
/// Instructions run since the machine started
long pglue_instructions(void);

/// bytes of what is left of the scratch block (after the guest's RAM, the VGA's,
/// the frame buffer and the fast path's blocks; a reserve stays), 64-byte
/// aligned, now taken; NULL if there isn't that much.
void *pglue_scratch_take(size_t bytes);
/// The guest powered off (APM)
int pglue_powered_off(void);

#ifdef __cplusplus
}
#endif
