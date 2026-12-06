#pragma once
// C side of the snes9x2005 integration (the core headers are C only)
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// host callbacks the C++ side provides
uint32_t snes_host_read_joypad(int port); // SNES_*_MASK bits
void snes_host_audio(const int16_t *stereo, size_t frames);
// the core's ROM buffer (MAX_ROM_SIZE + slack, one contiguous block)
void *snes_host_rom_alloc(size_t size);
void snes_host_rom_free(void *p);
// how the APU runs (APU_ASYNC_* in apu_blargg.h: 0 inline, 1 deferred (a
// test mode), 2 on a worker the host provides: snes_host_apu_thread_start etc.)
int snes_host_apu_mode(void);
// the drawing (snes_r1.h): 0 all on this thread as before; 1 each frame's
// first lines recorded and drawn at its end on this thread (a test); 2 those
// drawn on a worker the host provides (snes_host_r1_thread_start etc.)
int snes_host_r1_mode(void);

bool snes_glue_init(uint8_t *rom, size_t rom_size);
/// Like snes_glue_init, but the ROM file is read straight into the core's
/// ROM buffer (no separate copy of the file in PSRAM).
bool snes_glue_init_file(const char *path);
size_t snes_glue_rom_size(void); ///< bytes of ROM loaded (0 before init)
void snes_glue_deinit(void);
void snes_glue_reset(void);
// run one frame; render = whether the PPU should draw it (frameskip). False:
// it is drawn on both cores and the other core's part is not done yet; the
// drawing shows it then (snes_host_r1_present)
bool snes_glue_run_frame(bool render);
// the frame buffer the *next* frame will be drawn into / the last drawn one
// (with the drawing on both cores: the frame drawn into it before is shown
// first, completed here if the other core has not got to it)
uint8_t *snes_glue_screen_swap(void);
uint8_t *snes_glue_last_screen(void);
int snes_glue_width(void);
int snes_glue_height(void);
int snes_glue_pitch(void); // bytes
bool snes_glue_pal(void);
uint32_t snes_glue_audio_rate(void);
size_t snes_glue_state_size(void);
bool snes_glue_state_save(void *buf, size_t size);
bool snes_glue_state_load(const void *buf, size_t size);

#ifdef __cplusplus
}
#endif
