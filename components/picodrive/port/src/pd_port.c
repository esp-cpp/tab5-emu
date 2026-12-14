#include "pd_port.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <pico/pico_int.h>

static int pd_width = 320, pd_height = 224;
static int16_t pd_sound[2 * 2048];
static pd_audio_cb pd_audio;
static int pd_loaded;

// the cores' big tables, allocated at init (the platform builds them with
// -DPICOMEM_ALLOC and so on: no ~1 MB of .bss while no game uses them)
void fm68k_free_tables(void);
void Cz80_FreeTables(void);
void YM2612_FreeTables(void);
void PicoDraw2Free(void);

void lprintf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);
}

// no Mega CD here: its audio tracks never play
int mp3_get_bitrate(void *f, int size) { return -1; }
void mp3_start_play(void *f, int pos) {}
void mp3_update(s32 *buffer, int length, int stereo) {}
int ogg_get_length(void *f) { return -1; }
void ogg_start_play(void *f, int sample_offset) {}
void ogg_stop_play(void) {}
void ogg_update(s32 *buffer, int length, int stereo) {}

void emu_video_mode_change(int start_line, int line_count, int start_col, int col_count) {
  pd_height = line_count;
  pd_width = col_count;
}

void emu_32x_startup(void) {
  // the 32X renderer composes both layers into the RGB565 frame in one pass,
  // the MD layer kept as palette indices (PicoDrive's RGB mode converts every
  // MD line to RGB first, then overlays the 32X layer: twice the pixel work).
  // Also called when the 32X turns off (Pico32xShutdown(): ADEN cleared, or a
  // state from before the 32X started): the MD layer alone is RGB again then
  PicoDrawSetOutFormat((PicoIn.AHW & PAHW_32X) ? PDF_8BIT : PDF_RGB555, 0);
}

static void pd_write_sound(int len) {
  if (pd_audio)
    pd_audio(PicoIn.sndOut, len / 4); // len: bytes of stereo s16
}

int pd_init(int sound_rate, pd_audio_cb audio) {
  pd_audio = audio;
  PicoIn.opt = POPT_EN_STEREO | POPT_EN_FM | POPT_EN_PSG | POPT_EN_Z80 | POPT_EN_32X |
               POPT_EN_PWM | POPT_ACC_SPRITES | POPT_DIS_32C_BORDER;
#ifdef DRC_SH2
  PicoIn.opt |= POPT_EN_DRC;
#endif
  PicoIn.sndRate = sound_rate;
  PicoIn.autoRgnOrder = 0x184; // US, EU, JP
  PicoInit();
  PicoSetInputDevice(0, PICO_INPUT_PAD_6BTN);
  PicoSetInputDevice(1, PICO_INPUT_PAD_3BTN);
  return 0;
}

int pd_load(const char *path) {
  enum media_type_e type = PicoLoadMedia(path, NULL, 0, NULL, NULL, NULL, NULL);
  if (type != PM_MD_CART) {
    printf("pd: can't load %s (%d)\n", path, type);
    if (type > 0) // inserted, as another system's media: pd_deinit() unloads it
      pd_loaded = 1;
    return -1;
  }
  PicoDrawSetOutFormat(PDF_RGB555, 0);
  PicoLoopPrepare();
  PicoIn.writeSound = pd_write_sound;
  PicoIn.sndOut = pd_sound;
  PsndRerate(0);
  pd_loaded = 1;
  return 0;
}

int pd_is_32x(void) { return (PicoIn.AHW & PAHW_32X) != 0; }

int pd_is_pal(void) { return Pico.m.pal; }

void pd_run_frame(uint16_t pad, uint16_t *frame) {
  PicoIn.pad[0] = pad;
  PicoIn.skipFrame = frame == NULL;
  // drawn lines land at the top of the frame: PicoFrameStart() starts at line
  // 8 of the buffer in 224-line mode, 0 in 240-line mode. Taken from the VDP
  // as this frame will see it (emu_video_mode_change() reports a switch only
  // from inside the frame: a stale offset draws the first frame after a 224
  // -> 240 switch 8 lines above the buffer)
  if (frame)
    PicoDrawSetOutBuf(frame - ((Pico.video.reg[1] & 8) ? 0 : 8) * PD_MAX_WIDTH, PD_MAX_WIDTH * 2);
  PicoFrame();
}

void pd_video_size(int *width, int *height) {
  *width = pd_width;
  *height = pd_height;
}

void pd_reset(void) {
  pd_par_stop();
  PicoReset();
}

int pd_state(const char *path, int save) {
  pd_par_stop();
  return PicoState(path, save);
}

#ifdef P32X_SH2_THREAD
int pd_par_available(void) { return 1; }
void pd_par_start(void) { p32x_par_start(); }
void pd_par_stop(void) { p32x_par_stop(); }
int pd_par_work(void) { return p32x_par_work(); }
int pd_par_pending(void) { return p32x_par_pending(); }
void pd_par_set_ahead(int lines) { p32x_par_set_ahead(lines > 0 ? lines * 488 : 0); }
void plat_sh2_thread_kick(void) { pd_par_kick(); }
#else
int pd_par_available(void) { return 0; }
void pd_par_start(void) {}
void pd_par_stop(void) {}
int pd_par_work(void) { return 0; }
int pd_par_pending(void) { return 0; }
void pd_par_set_ahead(int lines) { (void)lines; }
#endif

#ifdef PD_SH2_STATS
void sh2_drc_dump_blocks(FILE *f);

void pd_dump_debug(void) {
  // for the profile: the translated blocks, and the SH-2s' memory to
  // disassemble them from (SDRAM and each SH-2's data array)
  FILE *f = fopen("/sdcard/saves/32x_blocks.txt", "w");
  if (f) {
    sh2_drc_dump_blocks(f);
    fclose(f);
  }
  if (Pico32xMem && (f = fopen("/sdcard/saves/32x_sdram.bin", "wb"))) {
    fwrite(Pico32xMem->sdram, 1, sizeof(Pico32xMem->sdram), f);
    fwrite(msh2.data_array, 1, sizeof(msh2.data_array), f);
    fwrite(ssh2.data_array, 1, sizeof(ssh2.data_array), f);
    fclose(f);
  }
}
#endif

void pd_deinit(void) {
  pd_par_stop();
  if (pd_loaded) {
    PicoCartUnload();
    pd_loaded = 0;
  }
  PicoExit();
  fm68k_free_tables();
  Cz80_FreeTables();
  YM2612_FreeTables();
  PicoDraw2Free();
}
