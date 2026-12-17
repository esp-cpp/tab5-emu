/* Code that runs from PSRAM for good, in builds that execute from flash (no
 * CONFIG_SPIRAM_XIP_FROM_PSRAM): what is not a game core's but needs PSRAM's
 * speed (LVGL and the GUI, which draw in software: from flash the launcher
 * redraws visibly). tools/bss_to_psram.py --psram-code renames it
 * .tab5_res*.
 *
 * Linked bytes: the bootloader can only load an image's flash and internal
 * RAM segments, so tools/post_link.py (after linking) copies .tab5_res's
 * linked bytes into its slot of .flash.tab5_res_store (below, part of the
 * image's rodata segment, so the boot-time SHA-256 covers it) and marks
 * .tab5_res NOBITS; src/ext_ram_data.c copies them back at boot, before the
 * other constructors.
 *
 * (The game cores, whose code was an overlay here, are emulator-SDK core
 * files now: components/emu-sdk.) */
SECTIONS
{
  .tab5_res ALIGN(128) :
  {
    _tab5_res_start = ABSOLUTE(.);
    *(.tab5_res .tab5_res.*)
    . = ALIGN(128);
    _tab5_res_end = ABSOLUTE(.);
  } > ext_ram_seg

  /* Flash: .tab5_res's slot (filled after linking). Directly after
   * .flash.tdata, in the same rodata segment of the image (.flash.tbss does
   * not advance the location). The BYTE() makes the section PROGBITS; it
   * must not be aligned itself (the gap would break the assert below). */
  .flash.tab5_res_store :
  {
    _tab5_res_store_start = ABSOLUTE(.);
    BYTE(0x4f)
    . = ALIGN(16); _tab5_res_lma = ABSOLUTE(.); . += SIZEOF(.tab5_res);
    . = ALIGN(16);
    _tab5_res_store_end = ABSOLUTE(.);
  } > flash_rodata_seg
  ASSERT(ADDR(.flash.tab5_res_store) == ADDR(.flash.tdata) + SIZEOF(.flash.tdata),
         "the PSRAM code's store must directly follow .flash.tdata (one rodata segment)")
}
/* the MMU driver keeps the virtual addresses up to here (the store's) */
_rodata_reserved_end = _tab5_res_store_end;
/* keep [PSRAM bss start, the PSRAM code's end) out of the PSRAM heap
 * (esp_psram.c; a later assignment wins, see ext_ram_data.ld) */
_ext_ram_noinit_end = _tab5_res_end;
ASSERT(_tab5_res_start >= _ext_ram_data_end, ".tab5_res must follow .ext_ram.data in PSRAM")
