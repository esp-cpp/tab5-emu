#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Make a game core's code runnable: in builds that execute from flash, the
/// cores share one PSRAM code overlay (overlay.ld) and this reads the named
/// core's code into it from its file on the SD card (if it is not the one
/// there already) and, on the core's first load, runs its static
/// constructors. The files are /sdcard/cores/<the first 8 hex digits of the
/// app's ELF SHA-256>/<core>.bin, written by the build (build/cores/): one
/// that is missing, damaged or made by another build fails the load
/// (tab5_overlay_error() says why). Call it before any of the core's code
/// runs (its cart's constructor) and only while no other core's code runs.
/// With XIP from PSRAM every core is always there and this does nothing.
///
/// `core` is the overlay member's name: gba, snes, genesis, doom, nes, gbc,
/// sms, msx, pico8, jk, darkforces, mgs, scummvm, picodrive or tpm. Returns
/// false for any other name.
///
/// TPM's code (3 MB) has a range of its own instead (overlay.ld): loading it
/// takes that much of the PSRAM heap and maps it there, until
/// tab5_overlay_release("tpm").
bool tab5_overlay_load(const char *core);

/// Give back the PSRAM a core's own range holds (only TPM has one; nothing
/// for the others, or when it is not loaded). Only while none of its code
/// runs.
void tab5_overlay_release(const char *core);

/// Log how many of the core files this firmware needs are on the card at
/// their size (one line; the others named). Nothing with XIP from PSRAM.
void tab5_overlay_report(void);

/// The core whose code is in the overlay now ("" for none; always "" with XIP
/// from PSRAM).
const char *tab5_overlay_loaded(void);

/// Why the last tab5_overlay_load() failed, as a sentence or two for the
/// player (the core file missing, damaged or another build's, no memory);
/// "" after one that worked.
const char *tab5_overlay_error(void);

/// The folder this firmware's core files go in (/sdcard/cores/<the first 8
/// hex digits of its ELF SHA-256>) into `dir`, and how many files it needs
/// there; 0 (and "") with XIP from PSRAM.
int tab5_overlay_core_files(char *dir, unsigned dir_size);

/// The i-th file this firmware needs there (0 .. tab5_overlay_core_files() - 1):
/// its core (the file is <core>.bin) and its size in bytes; false past the end.
bool tab5_overlay_core_file(int i, const char **core, unsigned *file_size);

#ifdef __cplusplus
}
#endif
