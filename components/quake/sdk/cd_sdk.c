// Quake's CD audio for the Quake core (in place of cd_null.c): the CD's tracks
// as files, as the 2021 release has them, <game>/music/trackNN.ogg (or the
// .wav tools/convert_music.py makes of one), else id1's; quake_music.cpp
// streams them. The "cd" command as the CD driver's: on, off, play, loop,
// stop, pause, resume, info.
#include <stdio.h>
#include <sys/stat.h>

#include "quakedef.h"
#include "quake_sdk.h"

static qboolean cd_enabled = true;
static int cd_track;        // the track playing (0: none)
static qboolean cd_looping;
static qboolean cd_paused;
static float cd_volume = -1; // (bgmvolume, as last passed on)

static qboolean file_exists(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
}

// the track's file (the game's, else id1's: the mission packs and mods that
// have no music of their own play the base game's), or false
static qboolean track_file(int track, char *path, int size) {
  static const char *const extensions[] = {"wav", "ogg"};
  // (com_gamedir is <base>/<game>: -basedir, not host_parms', is the base)
  char base_game[MAX_OSPATH + 8];
  const char *slash = strrchr(com_gamedir, '/');
  snprintf(base_game, sizeof(base_game), "%.*s/" GAMENAME, slash ? (int)(slash - com_gamedir) : 1,
           slash ? com_gamedir : ".");
  const char *const dirs[] = {com_gamedir, base_game};
  for (int d = 0; d < 2; d++) {
    for (int e = 0; e < 2; e++) {
      snprintf(path, size, "%s/music/track%02d.%s", dirs[d], track, extensions[e]);
      if (file_exists(path)) {
        return true;
      }
    }
  }
  return false;
}

void CDAudio_Play(byte track, qboolean looping) {
  char path[MAX_OSPATH + 32];
  if (!cd_enabled) {
    return;
  }
  // (the track playing already goes on: the next map has the same, or a
  // save game loaded)
  if (cd_track == track && cd_looping == looping && !cd_paused) {
    return;
  }
  CDAudio_Stop();
  // (track 1 is the CD's data)
  if (track < 2 || !track_file(track, path, sizeof(path))) {
    Con_DPrintf("CDAudio: no file for track %d\n", track);
    return;
  }
  if (qsdk_music_play(path, looping)) {
    cd_track = track;
    cd_looping = looping;
    cd_paused = false;
  }
}

void CDAudio_Stop(void) {
  if (cd_track) {
    qsdk_music_stop();
  }
  cd_track = 0;
  cd_paused = false;
}

void CDAudio_Pause(void) {
  if (cd_track && !cd_paused) {
    qsdk_music_pause(1);
    cd_paused = true;
  }
}

void CDAudio_Resume(void) {
  if (cd_track && cd_paused) {
    qsdk_music_pause(0);
    cd_paused = false;
  }
}

void CDAudio_Update(void) {
  if (bgmvolume.value != cd_volume) {
    cd_volume = bgmvolume.value;
    qsdk_music_volume(cd_volume);
  }
}

static void CD_f(void) {
  const char *command;
  if (Cmd_Argc() < 2) {
    Con_Printf("cd on | off | play <track> | loop <track> | stop | pause | resume | info\n");
    return;
  }
  command = Cmd_Argv(1);
  if (!Q_strcasecmp((char *)command, "on")) {
    cd_enabled = true;
  } else if (!Q_strcasecmp((char *)command, "off")) {
    CDAudio_Stop();
    cd_enabled = false;
  } else if (!Q_strcasecmp((char *)command, "play") || !Q_strcasecmp((char *)command, "loop")) {
    CDAudio_Stop(); // (the same track again: from its start)
    CDAudio_Play((byte)Q_atoi(Cmd_Argv(2)), !Q_strcasecmp((char *)command, "loop"));
  } else if (!Q_strcasecmp((char *)command, "stop")) {
    CDAudio_Stop();
  } else if (!Q_strcasecmp((char *)command, "pause")) {
    CDAudio_Pause();
  } else if (!Q_strcasecmp((char *)command, "resume")) {
    CDAudio_Resume();
  } else if (!Q_strcasecmp((char *)command, "info")) {
    if (cd_track) {
      Con_Printf("%s track %d%s\n", cd_paused ? "paused on" : cd_looping ? "looping" : "playing", cd_track,
                 cd_enabled ? "" : " (cd off)");
    } else {
      Con_Printf("no track playing%s\n", cd_enabled ? "" : " (cd off)");
    }
  }
}

int CDAudio_Init(void) {
  Cmd_AddCommand("cd", CD_f);
  return 0;
}

void CDAudio_Shutdown(void) { CDAudio_Stop(); }
