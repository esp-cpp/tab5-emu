# Metal Gear Solid, natively

Not an emulator: the FoxdieTeam decompilation of the game
([mgs_reversing](https://github.com/FoxdieTeam/mgs_reversing), via
davidmonterocrespo24's `esp32-port` branch) compiled for the ESP32-P4 against
[psyz](https://github.com/Xeeynamo/psyz) (his fork's `esp32` branch), a
PlayStation SDK reimplementation with a software GTE and GPU. The S3 port this
follows is described at
<https://velxio.dev/blog/posts/metal-gear-solid-on-esp32-s3/>.

Layout:

| | |
|---|---|
| `mgs_reversing/` | submodule: the game (497 C files) + its portable port layer (`port/`: PSX threads on FreeRTOS, the vblank, a virtual CD over files, the software GPU binding) |
| `psyz/` | submodule: psyz (`psyz/`) and the PSY-Q decomp libraries it builds on (`decomp/`) |
| `src/` | the Tab5 half of the platform layer: display (VRAM -> RGB565 -> the HAL), pads (the HAL's merged gamepad), data root, pause, lifecycle |
| `shim/` | the three headers the upstream build took from a private directory: `libpad.h`, `gtemac.h`, `libsn.h` |
| `psyq_sources.cmake` | the curated list of PSY-Q decomp units that build (from the SOTN port) |

## Game data

Nothing derived from the game is in this repository. Extract the files from
**your own** disc image with the upstream script and copy them to the card:

```sh
python3 components/mgs/mgs_reversing/port/extract_disc.py <your-disc.bin> <out-dir>
```

then put the result in a directory called `MGS` on the card (any case: the
game addresses its files as `cdrom:\MGS\NAME`), e.g. `/sdcard/mgs/STAGE.DIR`,
`RADIO.DAT`, `FACE.DAT`, ... The full 71 MB `STAGE.DIR` is wanted: it is read
sector by sector on demand, nothing is copied into RAM.

For the second disc, extract it the same way and put its files in a `DISC2`
directory inside that one (`/sdcard/mgs/DISC2/STAGE.DIR`, ...). When the
game asks for disc 2 (or for disc 1 again, from a save or the title), the
port swaps the files it reads from in place of the console's lid: press
START at the prompt and the game's own disc check runs as on the console.
Without the directory the game reports the wrong disc and asks again.

The script also writes `MGS/TEXT.DAT` (or only that, with `--text`): the item
and weapon descriptions of the menus, pulled from the disc's executable. The
decompilation targets MGS Integral and carries its Japanese descriptions as
byte arrays, which through the US disc's font draw as garbage; with the file
present the port patches in the disc's own English text at font load and
switches the glyph lookup to the US executable's table layout (its font has
no kana, so the button icons and the item-name brackets sit at different
indices). Without the file the menus show the Integral text.

The metadata entry points at the marker file:

```
mgs/STAGE.DIR,boxart/mgs.jpg,Metal Gear Solid
```

## Status

- The whole game builds (1 100-odd translation units, RISC-V toolchain:
  `-std=gnu17`, `-fno-strict-aliasing` and the PSY-Q-era diagnostic
  opt-outs, no Xtensa-specific flags).
- Boots the retail chain from the US disc: title, opening cutscene, the
  dock, the elevator, topside. Cutscenes play with their cameras and the
  frame-buffer feedback effects (zoom blur, underwater refraction); codec
  calls with portraits and text; sound effects, music and streamed speech.
- About 28 fps at the dock against the game's own 30 fps cap. Two
  rasterizer workers, one per core: the lead (core 1) parses the command
  stream into segments, and both draw them a band of 32 rows at a time,
  whichever is free taking the next band (the helper on core 0 runs below
  the game, in the time it leaves). A segment ends before anything the
  bands could disagree on -- VRAM uploads and moves, a primitive reading
  VRAM the segment drew (the frame-buffer effects) -- so the frames are
  those of one worker. The intro's heavy effects run 1.5x faster than with
  the fixed split row this replaced. Triangles are set up in the console's
  own arithmetic (the model Mednafen and DuckStation document): a replayed
  intro frame draws in 48 ms with two workers, 78 ms with one (52 and 84
  with psyz's earlier setup). The game draws with the GPU's "set mask bit"
  mode on, which used to keep it off all of psyz's fast paths; they take it
  now (the frame's clear on the P4's PPA, the 4bpp sprites, the row loops,
  long gouraud rows on the P4's vector unit): 40 ms and 59 ms, and the
  intro plays about 10% faster. The frame's conversion for the panel runs
  on the vector unit too (half the scanout's time on core 1).
- Save and load states from the pause menu (the game's static regions, its
  arena with every thread's stack, and where each thread goes on). A state
  loads in any later start of the game, also after a firmware update that
  leaves the arena where it was; not into another build of `mgs.core`.
- Pause, reset, relaunch and quit in place.
- Memory card: the game's own saves (Mei Ling's codec frequency, 140.85;
  the title's load) go to `/sdcard/saves/mgs_card1.mcd`, a raw 128 KB card
  image as PC emulators use, made the first time the game looks. Unlike
  save states they survive any rebuild.
- Both discs: the disc change screen swaps to `DISC2` and the game goes on
  to disc 2's first stage; a save state taken on disc 2 reinserts it.
- Not done: full-motion video (MDEC,
  movies are skipped). 56 of the 96 stages have decompiled actors upstream.

## Measuring

The pause menu writes the last five frames' GPU batches to the card next
to a VRAM dump (`/sdcard/mgs_gpu_frame.bin`, `/sdcard/mgs_vram.bin`). At
the next cart start the rasterizer replays them before the game runs: each
frame rendered by the exact single-worker path to `mgs_cmp_f*.bin`, the
newest compared pixel for pixel under every optimisation (`[cmp]` lines),
then timed with two workers and with one (`[bench] frame replay`). (Such a
build rewrites the two files at every pause or quit: keep a copy to replay
the same frame from build to build.) The serial telemetry every 120 frames
covers the lead's and the helper's raster time, the helper's share of the
bands, the display-list walk and the audio and CD counters.

Development switches in psyz: `SOFT_RASTER_PROF_SPANS` profiles the drawing
loops (`Draw_ProfReport`: cycles per pixel by triangle case, setup, sprites,
fills...); `PSYZ_BAND_CHECK` draws every batch with one worker and again in
bands and compares all of VRAM.

## Where things are decided

- `mgs_reversing` carries three small platform hooks on a local `esp32p4`
  branch (SD root, mts stack memory, a pause flag); they are weak / defaulted
  so the S3 build is unaffected.
- mts task stacks live in PSRAM (`MGS_THREAD_STACK_CAPS`): the Tab5's internal
  RAM is its scarce memory, and unlike the S3 boards nothing here reads disc
  data from flash while the game runs (the cache hazard that forced internal
  stacks upstream).
- The game's `.bss` is moved to PSRAM after the archive is built
  (`tools/bss_to_psram.py`), as for the other cores.
- Every mts task and the vblank tick are pinned to core 0 (they must share a
  core, see `port/esp32_vblank.c`); the scanout and the HAL's video task run
  on core 1.
