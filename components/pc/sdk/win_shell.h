// The program Windows 95 starts in place of its desktop: the shell= line of
// [boot] in C:\WINDOWS\SYSTEM.INI, changed on a disk image while no PC runs from
// it. A program there has the machine to itself, without Explorer. Windows stays
// when it ends, with an empty screen (pc_core.cpp's ProgramEnd shuts it down).
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// `program` ("C:\..." with its long or short names; it must be there), or NULL:
/// the shell there was before the first change, which SYSTEM.INI keeps in a
/// comment. 1: the image was changed; 0: nothing to do (also: no Windows on a
/// FAT16 partition, and no program asked for); -1: it can't, and why; -2: it is
/// half changed (the card can't be written). While it is changed, what was there
/// is in <image>.undo; a call after one that was cut off puts that back first
int win_shell(const char *image, const char *program, char *why, size_t why_size);

/// Called before each of its writes to the image, if set: 0, or it isn't written
extern int (*win_shell_before_write)(uint32_t sector, uint32_t count);

#ifdef __cplusplus
}
#endif
