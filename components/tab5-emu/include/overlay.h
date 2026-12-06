#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Make a game core's code runnable: in builds that execute from flash, the
/// cores share one PSRAM code overlay (overlay.ld) and this copies the named
/// core's code into it (if it is not the one there already) and, on the
/// core's first load, runs its static constructors. Call it before any of
/// the core's code runs (its cart's constructor) and only while no other
/// core's code runs. With XIP from PSRAM every core is always there and this
/// does nothing.
///
/// `core` is the overlay member's name: gba, snes, genesis, doom, nes, gbc,
/// sms, msx, pico8, jk, darkforces, mgs, scummvm or tpm. Returns false for
/// any other name.
///
/// TPM's code (3 MB) has a range of its own instead (overlay.ld): loading it
/// takes that much of the PSRAM heap and maps it there, until
/// tab5_overlay_release("tpm").
bool tab5_overlay_load(const char *core);

/// Give back the PSRAM a core's own range holds (only TPM has one; nothing
/// for the others, or when it is not loaded). Only while none of its code
/// runs.
void tab5_overlay_release(const char *core);

/// The core whose code is in the overlay now ("" for none; always "" with XIP
/// from PSRAM).
const char *tab5_overlay_loaded(void);

#ifdef __cplusplus
}
#endif
