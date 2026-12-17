/* Metal Gear Solid's emulator-SDK core: where the game's statics begin (the
 * first of the game's objects in the link, sdk/CMakeLists.txt): the linker
 * puts each object's .data, .sdata and .bss in link order, so the game's (the
 * decompilation, psyz, the PSY-Q libraries and the port, without the glue or
 * the SDK's) lie between these markers. src/mgs.cpp's save states and restart
 * take them (the firmware build's _mgs_* ranges, from components/mgs/linker.lf). */
__attribute__((section(".data.mgs_statics_begin"), aligned(16))) char _mgs_data_start[16] = {1};
__attribute__((section(".sdata.mgs_statics_begin"), aligned(16))) char _mgs_sdata_start[16] = {1};
__attribute__((section(".bss.mgs_statics_begin"), aligned(16))) char _mgs_bss_start[16];
