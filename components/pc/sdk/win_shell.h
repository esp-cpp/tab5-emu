// The program Windows 95 (or 3.1) starts in place of its desktop: the shell= line
// of [boot] in C:\WINDOWS\SYSTEM.INI, changed on a disk image while no PC runs
// from it. A program there has the machine to itself, without Explorer, and
// Windows ends when it does.
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/// `program` ("C:\..." with its long or short names; it must be there), or NULL:
/// the shell there was before the first change, which SYSTEM.INI keeps in a
/// comment. 1: the image was changed; 0: nothing to do; -1: it can't, and why
/// (the image is as it was, unless writing it failed)
int win_shell(const char *image, const char *program, char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
