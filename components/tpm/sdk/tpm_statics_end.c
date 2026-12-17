/* The Phantom Menace's emulator-SDK core: where the game's statics end (the
 * last of the recompiled game's, its runtime's and psyz's objects in the link,
 * sdk/CMakeLists.txt): the linker puts each object's .data and .bss in link
 * order, so theirs lie between these markers, what src/tpm_engine.cpp puts
 * back between launches and takes into save states (the firmware build's
 * _tpm_* ranges, from tpm_rt.ld). */
__attribute__((section(".data.tpm_statics_end"), aligned(16))) char _tpm_data_end[16] = {1};
__attribute__((section(".bss.tpm_statics_end"), aligned(16))) char _tpm_bss_end[16];
