// Quake's platform layer on the emulator SDK (the engine side: C, since
// Quake's headers are not C++): its files, time, errors, the video and sound
// drivers' halves the engine calls, and its input, which quake_core.cpp reads
// from the firmware (quake_sdk.h). In place of quakegeneric's sys_null.c,
// in_null.c and quakegeneric.c.
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "quakedef.h"
#include "quakegeneric.h"

#include "quake_sdk.h"

// ---------------------------------------------------------------------------
// leaving the engine: Sys_Error / Sys_Quit jump back to the qglue_* call
// that entered it
// ---------------------------------------------------------------------------

extern jmp_buf host_abortserver; // (host.c: where Host_Error goes)

static jmp_buf glue_exit;
static int glue_inside;
static char glue_error[256];

enum { GLUE_QUIT = 1, GLUE_ERROR = 2 };

static void glue_leave(int why) {
  if (glue_inside) {
    longjmp(glue_exit, why);
  }
  // (not inside a qglue_* call: nothing to return to)
  qsdk_fatal(glue_error[0] ? glue_error : "Quake stopped outside its frame");
}

// ---------------------------------------------------------------------------
// Sys_*: files (a table of FILE*, all closed when the game ends), time,
// messages
// ---------------------------------------------------------------------------

qboolean isDedicated; // (never: a local game)

#define MAX_HANDLES 32
static FILE *sys_handles[MAX_HANDLES];

static int find_handle(void) {
  for (int i = 1; i < MAX_HANDLES; i++) {
    if (!sys_handles[i]) {
      return i;
    }
  }
  Sys_Error("out of handles");
  return -1;
}

static int file_length(FILE *f) {
  const long pos = ftell(f);
  fseek(f, 0, SEEK_END);
  const long end = ftell(f);
  fseek(f, pos, SEEK_SET);
  return (int)end;
}

int Sys_FileOpenRead(char *path, int *hndl) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    *hndl = -1;
    return -1;
  }
  const int i = find_handle();
  sys_handles[i] = f;
  *hndl = i;
  return file_length(f);
}

int Sys_FileOpenWrite(char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) {
    Sys_Error("Error opening %s", path);
  }
  const int i = find_handle();
  sys_handles[i] = f;
  return i;
}

void Sys_FileClose(int handle) {
  if (handle > 0 && handle < MAX_HANDLES && sys_handles[handle]) {
    fclose(sys_handles[handle]);
    sys_handles[handle] = NULL;
  }
}

void Sys_FileSeek(int handle, int position) { fseek(sys_handles[handle], position, SEEK_SET); }

int Sys_FileRead(int handle, void *dest, int count) { return (int)fread(dest, 1, count, sys_handles[handle]); }

int Sys_FileWrite(int handle, void *data, int count) { return (int)fwrite(data, 1, count, sys_handles[handle]); }

int Sys_FileTime(char *path) {
  struct stat st;
  return stat(path, &st) == 0 ? 1 : -1;
}

void Sys_mkdir(char *path) { mkdir(path, 0777); }

void Sys_MakeCodeWriteable(unsigned long startaddr, unsigned long length) {}

void Sys_DebugLog(char *file, char *fmt, ...) {}

void Sys_Error(char *error, ...) {
  va_list args;
  va_start(args, error);
  vsnprintf(glue_error, sizeof glue_error, error, args);
  va_end(args);
  glue_leave(GLUE_ERROR);
}

void Sys_Printf(char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  qsdk_vprint(0, fmt, args);
  va_end(args);
}

void Sys_Quit(void) { glue_leave(GLUE_QUIT); }

double Sys_FloatTime(void) {
  static double base;
  const double now = qsdk_seconds();
  if (base == 0) {
    base = now - 1.0;
  }
  return now - base;
}

char *Sys_ConsoleInput(void) { return NULL; }
void Sys_Sleep(void) {}

// A frame's input is IN_Commands'. SCR_ModalMessage ("start a new game?")
// waits in a loop of its own on this for y, n or Escape (key_count is -1 while
// it does): the input from here, with the game pad's and touch controls' Enter
// as y; and the firmware's pause and stop go on meanwhile (qsdk_modal_wait).
void Sys_SendKeyEvents(void) {
  int down, key;
  if (key_count >= 0) {
    return;
  }
  if (qsdk_modal_wait()) {
    key_lastpress = K_ESCAPE; // (the game is stopping: "no", and the frame ends)
    return;
  }
  qsdk_input_poll(1);
  while (qsdk_input_key(&down, &key)) {
    // (a press: key_lastpress is a release's key too, and the Enter that
    // opened the question is let go in here)
    Key_Event(down && key == K_ENTER ? 'y' : key, down);
  }
}
void Sys_HighFPPrecision(void) {}
void Sys_LowFPPrecision(void) {}

// ---------------------------------------------------------------------------
// video: vid_null.c's buffers, shown through the firmware
// ---------------------------------------------------------------------------

static uint8_t glue_palette[768];
static int glue_palette_changed;
static const uint8_t *glue_last_frame;

void QG_Init(void) {}
void QG_Quit(void) { glue_leave(GLUE_QUIT); }

void QG_SetPalette(unsigned char palette[768]) {
  memcpy(glue_palette, palette, sizeof glue_palette);
  glue_palette_changed = 1;
}

void QG_DrawFrame(void *pixels) {
  glue_last_frame = pixels;
  qsdk_frame(pixels, glue_palette_changed ? glue_palette : NULL);
  glue_palette_changed = 0;
}

void qglue_frame_rgb565(uint16_t *out) {
  const uint8_t *src = glue_last_frame;
  const int n = QUAKEGENERIC_RES_X * QUAKEGENERIC_RES_Y;
  if (!src) {
    memset(out, 0, n * 2);
    return;
  }
  for (int i = 0; i < n; i++) {
    const uint8_t *c = glue_palette + 3 * src[i];
    out[i] = (uint16_t)(((c[0] & 0xF8) << 8) | ((c[1] & 0xFC) << 3) | (c[2] >> 3));
  }
}

// ---------------------------------------------------------------------------
// sound: the engine mixes into the core's ring, which the firmware plays
// ---------------------------------------------------------------------------

qboolean SNDDMA_Init(void) {
  int frames = 0, rate = 0;
  int16_t *ring = qsdk_sound_ring(&frames, &rate);
  if (!ring) {
    return false;
  }
  shm = &sn;
  shm->splitbuffer = 0;
  shm->speed = rate;
  shm->samplebits = 16;
  shm->channels = 2;
  shm->soundalive = true;
  shm->samples = frames * 2; // (mono samples)
  shm->samplepos = 0;
  shm->submission_chunk = 1;
  shm->buffer = (unsigned char *)ring;
  return true;
}

int SNDDMA_GetDMAPos(void) {
  if (!shm) {
    return 0;
  }
  shm->samplepos = qsdk_sound_position() * 2;
  return shm->samplepos;
}

void SNDDMA_Shutdown(void) {}
void SNDDMA_Submit(void) {}

// ---------------------------------------------------------------------------
// input: the keys as key events, the analog controls on top of the
// keyboard's move (in place of in_null.c)
// ---------------------------------------------------------------------------

void IN_Init(void) {}
void IN_Shutdown(void) {}

void IN_Commands(void) {
  int down, key;
  qsdk_input_poll(key_dest != key_game);
  while (qsdk_input_key(&down, &key)) {
    Key_Event(key, down);
  }
}

void IN_Move(usercmd_t *cmd) {
  qsdk_move_t m;
  qsdk_input_move(&m);
  if (key_dest != key_game) {
    return;
  }
  // the sticks: all the way is running (the keys with Shift; the server
  // caps it at sv_maxspeed), less is walking slower
  const float run = cl_movespeedkey.value;
  cmd->forwardmove += m.forward * (m.forward > 0 ? cl_forwardspeed.value : cl_backspeed.value) * run;
  cmd->sidemove += m.side * cl_sidespeed.value * run;
  // turning (degrees per second) and the mouse: free look, without +mlook
  float yaw = m.yaw_speed * (float)host_frametime;
  float pitch = m.pitch_speed * (float)host_frametime + m_pitch.value * sensitivity.value * (float)m.mouse_y;
  if (in_strafe.state & 1) {
    cmd->sidemove += m_side.value * sensitivity.value * (float)m.mouse_x; // (+strafe: the mouse strafes)
  } else {
    yaw -= m_yaw.value * sensitivity.value * (float)m.mouse_x;
  }
  cl.viewangles[YAW] += yaw;
  if (pitch != 0) {
    V_StopPitchDrift();
    cl.viewangles[PITCH] += pitch;
    if (cl.viewangles[PITCH] > 80) {
      cl.viewangles[PITCH] = 80;
    }
    if (cl.viewangles[PITCH] < -70) {
      cl.viewangles[PITCH] = -70;
    }
  }
}

void IN_ClearStates(void) {}

extern qboolean keydown[256]; // (keys.c)

void qglue_release_keys(void) {
  for (int k = 0; k < 256; k++) {
    if (keydown[k]) {
      Key_Event(k, false);
    }
  }
}

// ---------------------------------------------------------------------------
// the engine's entry points, for quake_core.cpp
// ---------------------------------------------------------------------------

const char *qglue_error(void) { return glue_error; }

// The binds for a game with no default.cfg of its own (the 2021 release's id1:
// its engine has them built in). They go ahead of quake.rc, so the player's
// config.cfg still has the last word. The game pad and touch controls press
// these keys (quake_core.cpp); a keyboard and mouse get the usual ones.
static const char default_config[] =
    "unbindall\n"
    "bind UPARROW +forward\n"
    "bind DOWNARROW +back\n"
    "bind LEFTARROW +left\n"
    "bind RIGHTARROW +right\n"
    "bind w +forward\n"
    "bind s +back\n"
    "bind a +moveleft\n"
    "bind d +moveright\n"
    "bind SPACE +jump\n"
    "bind CTRL +attack\n"
    "bind MOUSE1 +attack\n"
    "bind MOUSE2 +jump\n"
    "bind SHIFT +speed\n"
    "bind ALT +strafe\n"
    "bind TAB +showscores\n"
    "bind 1 \"impulse 1\"\n"
    "bind 2 \"impulse 2\"\n"
    "bind 3 \"impulse 3\"\n"
    "bind 4 \"impulse 4\"\n"
    "bind 5 \"impulse 5\"\n"
    "bind 6 \"impulse 6\"\n"
    "bind 7 \"impulse 7\"\n"
    "bind 8 \"impulse 8\"\n"
    "bind / \"impulse 10\"\n"
    "bind MWHEELUP \"impulse 10\"\n"
    "bind MWHEELDOWN \"impulse 12\"\n"
    "bind ` toggleconsole\n"
    "bind PAUSE pause\n";

int qglue_init(int argc, char **argv, void *memory, int bytes) {
  static quakeparms_t parms;
  glue_error[0] = 0;
  glue_inside = 1;
  const int why = setjmp(glue_exit);
  if (why) {
    glue_inside = 0;
    if (!glue_error[0]) {
      strcpy(glue_error, "Quake quit while starting");
    }
    return -1;
  }
  parms.memsize = bytes;
  parms.membase = memory;
  parms.basedir = ".";
  COM_InitArgv(argc, argv);
  parms.argc = com_argc;
  parms.argv = com_argv;
  Host_Init(&parms);
  int handle;
  if (COM_OpenFile("default.cfg", &handle) < 0) {
    Cbuf_InsertText((char *)default_config);
  } else {
    COM_CloseFile(handle);
  }
  glue_inside = 0;
  return 0;
}

// the game pad's and touch controls' extra binds, when the player's
// config has none of its own for them (default.cfg's unbindall leaves an
// empty one)
static void default_binds(void) {
  if (!keybindings[K_AUX1] || !keybindings[K_AUX1][0]) {
    Key_SetBinding(K_AUX1, "impulse 12"); // the previous weapon
  }
}

int qglue_frame(double seconds) {
  static qboolean binds_done;
  glue_inside = 1;
  const int why = setjmp(glue_exit);
  if (why) {
    glue_inside = 0;
    return why == GLUE_QUIT ? 1 : -1;
  }
  Host_Frame(seconds);
  // (after the first frame that ran: it ran quake.rc, the configs; the frames
  // before it were too soon, Host_FilterTime's)
  if (!binds_done && host_framecount > 0) {
    binds_done = true;
    default_binds();
  }
  // each map's memory, once it is in: what a mod or a bigger map has left
  // (the cache, models and sounds, lives in the free part, evicted as needed)
  static struct model_s *world;
  if (cls.signon == SIGNONS && cl.worldmodel != world) {
    extern int hunk_low_used, hunk_high_used, hunk_size;
    world = cl.worldmodel;
    Con_Printf("%s: hunk %d KB used of %d KB (%d KB free)\n", world ? world->name : "?",
               (hunk_low_used + hunk_high_used) >> 10, hunk_size >> 10,
               (hunk_size - hunk_low_used - hunk_high_used) >> 10);
  }
  glue_inside = 0;
  return 0;
}

void qglue_shutdown(void) {
  glue_inside = 1;
  if (!setjmp(glue_exit)) {
    CL_Disconnect(); // (a demo playing: its file, which only this closes)
    Host_Shutdown();
  }
  glue_inside = 0;
  for (int i = 0; i < MAX_HANDLES; i++) {
    if (sys_handles[i]) {
      fclose(sys_handles[i]);
      sys_handles[i] = NULL;
    }
  }
}

// (a save game's errors: Host_Error drops the game, as in a frame, and the
// engine goes on; Sys_Error and Sys_Quit end it: -1)
int qglue_save(const char *path) {
  volatile int ok = 0;
  glue_inside = 1;
  if (setjmp(glue_exit)) {
    glue_inside = 0;
    return -1;
  }
  if (!setjmp(host_abortserver)) {
    ok = Host_SaveGameToPath(path);
  }
  glue_inside = 0;
  return ok;
}

int qglue_load(const char *path) {
  volatile int ok = 0;
  glue_inside = 1;
  if (setjmp(glue_exit)) {
    glue_inside = 0;
    return -1;
  }
  if (!setjmp(host_abortserver)) {
    SCR_BeginLoadingPlaque();
    ok = Host_LoadGameFromPath(path);
  }
  if (!ok) {
    SCR_EndLoadingPlaque(); // (a file it could not read: the screen as it was)
  }
  glue_inside = 0;
  return ok;
}

void qglue_restart(void) {
  glue_inside = 1;
  if (!setjmp(glue_exit)) {
    Cbuf_AddText("restart\n");
  }
  glue_inside = 0;
}
