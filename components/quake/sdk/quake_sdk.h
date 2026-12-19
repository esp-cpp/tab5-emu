// The Quake core's two halves: quake_glue.c is the engine's platform layer
// (C: Quake's headers are not C++), quake_core.cpp the emulator-SDK side
// (C++). This is what they call of each other.
#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---------------------------------------------------------------------------
// quake_core.cpp, for the engine glue
// ---------------------------------------------------------------------------

/// The console (error: the firmware's error level)
void qsdk_vprint(int error, const char *fmt, va_list args);
/// Stop with a message (an error outside the engine's frame)
void qsdk_fatal(const char *why);
/// Seconds since boot
double qsdk_seconds(void);

/// The engine's heap: the firmware's PSRAM, each block remembered, so that
/// whatever the engine leaves allocated is freed when the game ends
void *qsdk_malloc(size_t bytes);
void *qsdk_calloc(size_t count, size_t bytes);
void *qsdk_realloc(void *p, size_t bytes);
void qsdk_free(void *p);

/// A frame the engine drew (8-bit, width x height); palette: its 768-byte
/// RGB palette when it changed since the last frame, else null
void qsdk_frame(const uint8_t *pixels, const uint8_t *palette);

/// The ring of 16-bit stereo samples the engine mixes into, and how far the
/// firmware has played it (in frames, wrapping at the ring's size)
int16_t *qsdk_sound_ring(int *frames, int *rate);
int qsdk_sound_position(void);

/// Music (quake_music.cpp): the CD's tracks as files, IMA ADPCM .wav or Ogg
/// Vorbis, streamed on a task of their own and mixed into what the sound task
/// plays. play: 0 if it could not start the streamer (a file it cannot read
/// plays as silence, with a message); volume: bgmvolume (0..1)
int qsdk_music_play(const char *path, int loop);
void qsdk_music_stop(void);
void qsdk_music_pause(int paused);
void qsdk_music_volume(float volume);
/// (the sound task's: the music added to `frames` of stereo at `rate`)
void qsdk_music_mix(int16_t *stereo, int frames, int rate);
/// The streamer stopped and freed (the game is over)
void qsdk_music_shutdown(void);

/// The engine waits in SCR_ModalMessage ("start a new game?"): a moment's
/// sleep, parked while the firmware pauses the game; 1 if it is stopping
int qsdk_modal_wait(void);

/// Input, once per engine frame: the key events since the last call
/// (Quake's key numbers; menu: Quake's menu or console has the keys)
void qsdk_input_poll(int menu);
int qsdk_input_key(int *down, int *key);
/// The analog controls: movement (-1..1, +forward, +right), turning
/// (degrees per second, +left, +down) and the mouse (counts, +right, +down)
typedef struct {
  float forward, side;
  float yaw_speed, pitch_speed;
  int mouse_x, mouse_y;
} qsdk_move_t;
void qsdk_input_move(qsdk_move_t *move);

// ---------------------------------------------------------------------------
// quake_glue.c, for the SDK side (all on the engine's task)
// ---------------------------------------------------------------------------

/// Host_Init with the game's arguments, its hunk in `memory`: 0, or -1 with
/// qglue_error() saying why
int qglue_init(int argc, char **argv, void *memory, int bytes);
/// One Host_Frame: 0, 1 when the player quit (Quake's own menu), -1 on an
/// error (qglue_error())
int qglue_frame(double seconds);
/// Host_Shutdown (writes config.cfg) and the engine's files closed
void qglue_shutdown(void);
const char *qglue_error(void);
/// The firmware's save states: Quake's save game, on a path: 1, 0 if it
/// could not (no game to save, a file it cannot read), -1 if the engine ended
/// meanwhile (Sys_Error, Sys_Quit: qglue_error())
int qglue_save(const char *path);
int qglue_load(const char *path);
/// Restart the map being played (the firmware's reset)
void qglue_restart(void);
/// The most recent frame, as RGB565 (width x height)
void qglue_frame_rgb565(uint16_t *out);
/// Every key the engine holds down let go (after the pause menu)
void qglue_release_keys(void);

#ifdef __cplusplus
}
#endif
