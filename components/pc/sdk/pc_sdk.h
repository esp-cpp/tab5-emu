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

/// A frame (pglue_vga_step()): the guest's picture, its mode's size, pitch pixels from line to
/// line. In the VGA's own memory where the firmware can show it from there
/// (Windows' 256-colour and 16-bit modes), else in the frame buffer it was
/// drawn into. RGB565, or 8 bits a pixel with their colours in palette
typedef struct {
  const void *pixels;
  const uint16_t *palette;
  int w, h, pitch;
} PgluePicture;

/// How the PC starts
typedef struct {
  int start_program; ///< with the ini's [start] program in place of Windows' desktop (win_shell.h)
  int resume;        ///< where it was, if it was kept (pglue_end())
  int go_back;       ///< after a session that was cut off: with the disk as it was before that (and the PC, if it was kept)
  int last_shutdown; ///< from the beginning, with the disk as it was when the PC was shut down last: once, when this changes to 1
} PglueStart;
/// The machine of the ini file at `ini_path` (tiny386's format; paths in it
/// relative to its folder), its RAM and VGA RAM in `memory`: 0, or -1 (-2: too
/// little memory) with pglue_error() saying why. width / height: its frame buffer's (the ini's
/// [display], at most the given ones)
int pglue_init(const char *ini_path, const PglueStart *how, void *memory, size_t bytes, int *width, int *height);
/// It went on where it was: what pglue_end() was given to keep. NULL: it started anew
#define PGLUE_KEEP_BYTES 64
const void *pglue_resumed(void);
/// The end of the session, with all its tasks gone: the PC was shut down; or it is kept as it is (with
/// PGLUE_KEEP_BYTES of the core's own), 2.5 s for 12 MB of RAM; or neither; or it never ran. 0, or -1: it couldn't be kept
typedef enum { PGLUE_SHUT_DOWN, PGLUE_KEEP, PGLUE_DROP, PGLUE_NOT_RUN } PglueEnd;
int pglue_can_keep(void);
int pglue_end(PglueEnd how, const void *keep);
/// The picture as it is, darker, and a line of text over it (its tasks gone): shown while the PC is kept
void pglue_picture_with(const char *text, PgluePicture *p);
const char *pglue_error(void);
/// Run the CPU a while (pc_step: 512 instructions, the devices between)
void pglue_step(void);
/// Reset the machine (at its next step)
void pglue_reset(void);
/// The VGA's retrace, and at its end a frame, if the picture may have changed:
/// 1 when there is one
int pglue_vga_step(void);
void pglue_picture(PgluePicture *p);
/// How many frames a second at most while the guest is busy, in modes of
/// 640x480 and more (30 while it has time)
void pglue_busy_frames(int per_second);
/// `frames` of 44.1 kHz 16-bit stereo, what the sound devices play
void pglue_audio(int16_t *stereo, int frames);
/// A key (Linux's input key codes, as tiny386 takes them) and the PS/2
/// mouse (dy positive down; buttons bit 0 left, 1 right, 2 middle). On the
/// machine's task.
void pglue_key(int keycode, int down);
void pglue_mouse(int dx, int dy, int dz, int buttons);
/// Instructions run since the machine started
long pglue_instructions(void);
/// Microseconds the CPU was halted since then (wrapping at 32 bits)
uint32_t pglue_idle_us(void);
/// The CPU is in real mode: Windows (95) doesn't run, not yet or no more
int pglue_real_mode(void);
/// It has paging on: Windows runs (or another protected mode system)
int pglue_paging(void);
/// Windows was given the ini's program in place of its desktop (a PC that goes on where it was: as it was told)
int pglue_no_desktop(void);
void pglue_set_no_desktop(int on);

/// bytes of what is left of the scratch block (after the guest's RAM, the VGA's,
/// the frame buffer and the fast path's blocks; a reserve stays), 64-byte
/// aligned, now taken; NULL if there isn't that much.
void *pglue_scratch_take(size_t bytes);
/// The guest powered off (APM)
int pglue_powered_off(void);

#ifdef __cplusplus
}
#endif
