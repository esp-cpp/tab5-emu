# Star Wars Episode I: The Phantom Menace, natively

The PlayStation game (Big Ape Productions / LucasArts, 1999), USA Rev 1
(`SLUS_008.84`), running natively on the ESP32-P4 through
[tpm-decomp](https://github.com/esp-cpp/tpm-decomp) (submodule `tpm-decomp/`).
The game's functions are C. What is left of its executable, Sony's libraries and
the start code, is read from **your** disc image on the card and translated to
RISC-V machine code when the game starts. The runtime around both is the
PlayStation (BIOS, interrupts, DMA, CD-ROM, GPU ports), on psyz's software
rasterizer, GTE and SPU, the same pieces the Metal Gear Solid port in
`components/mgs` uses. It is an
[emulator SDK](https://github.com/esp-cpp/emu-sdk) core: `tpm.core` (`sdk/`),
which the firmware loads from the card when the game starts.

How it works, with diagrams: [docs/PLAYSTATION.md](../../docs/PLAYSTATION.md).

## Decompiled C and translated code

All 869 functions of the game are decompiled (2026-12-24). Each was checked
against the original, and read a second time. They run in place of the
translated ones (`tpm-decomp/recomp/native.us.txt`). The two kinds of code share
the game's data as it is, because the game's pointers are the Tab5's own
addresses.

The translator (`tpm-decomp/recomp/rv`) still goes through the whole executable
each time the game starts, in about a second. Its result is only ever in the
Tab5's memory. So:

- `tpm.core` has nothing read from the disc in it: the ones CI builds and the web
  page installs are complete. To play you need the disc image, on the card.
- tpm-decomp holds only original work: the decompiled C, the translator, the
  runtime, and configuration that names addresses in the executable.

**What is left to do:**

- **A matching decompilation**: C that compiles with the original toolchain
  (PSY-Q 4.3, GCC 2.8.1) back to the byte-identical executable, as
  [mgs_reversing](https://github.com/FoxdieTeam/mgs_reversing) does for Metal Gear
  Solid. Today's C does the same as the original, but not with the same
  instructions yet.
- **A build without the executable's code**: the libraries' functions that are
  left replaced by psyz's, so that only the game's data comes from the disc.

Help is very welcome. See tpm-decomp's
[docs/PLAN.md](https://github.com/esp-cpp/tpm-decomp/blob/main/docs/PLAN.md) and
[docs/DECOMPILING.md](https://github.com/esp-cpp/tpm-decomp/blob/main/docs/DECOMPILING.md).

(Until 2026-12 the executable was recompiled to C on your PC, by
`tools/recomp.py`, and `tpm.core` was yours alone. That C is still what the
translator is checked against, frame by frame.)

## Building

Nothing to set up: the firmware's build makes `tpm.core` with the other core
files (`idf.py build`), passing it the "Star Wars Episode I" settings of
`idf.py menuconfig` (`sdk/CMakeLists.txt`, by the same names less `CONFIG_`).
On its own:

```sh
cmake -S sdk -B build-sdk -G Ninja -DEMU_SDK_DIR=<emu-sdk> -DEMU_SDK_ESPP_DIR=<espp> \
      -DCMAKE_TOOLCHAIN_FILE=<emu-sdk>/cmake/toolchain-esp32p4.cmake
cmake --build build-sdk   # -> build-sdk/tpm.core, for /sdcard/cores/
```

## On the SD card

The disc image: the `.bin` of a bin/cue rip (raw 2352-byte sectors, one
track). The executable is read out of it, so nothing else is needed:

```
/sdcard/tpm/Star Wars - Episode I - The Phantom Menace (USA) (Rev 1).bin
```

and a metadata entry (the path names the cart; the file itself may be absent):

```
tpm/SLUS_008.84,boxart/tpm.jpg,Star Wars Episode I: The Phantom Menace
```

Only USA Rev 1 works: the translator knows that executable, and checks it. If
the image is missing or another one, the launcher says so.

## Running

https://github.com/user-attachments/assets/a1001e13-553d-4048-aa23-dba5409316e3

Status (2026-12-24, on the Tab5): plays from the card through the
memory-card notice, the intro movie, the title menu and the levels, with
sound effects, music, speech and the full-motion movies. In the levels it draws
**28 to 30 frames a second** against the game's 30: 29.4 on average over all 11,
28.3 in the slowest, level 3. (That one draws 29.3 since the frame's conversion is
on the vector unit again, 2026-12-25.) A level loads in about 4 s. Save and load states from the
pause menu (3.8 MB each; save 1 s, load 0.4 s).

- Threads on CPU 0:
  - the game (`tpm_game`);
  - the SPU's mixing (`tpm_spu`): the game's thread still picks every chunk, and
    waits for one only before it touches the SPU again;
  - a helper for the drawing (`tpm_gpuh`), below the game: it draws bands of
    rows in the time the game leaves.
- Threads on CPU 1:
  - the GPU's command stream (`tpm_gpu`): the rasterizer, behind the game's back
    like the real GPU's FIFO. A vblank marker in the queue converts the displayed
    rows to RGB565 once the drawing before it is done;
  - DrawOTag's lists (`tpm_list`): the game's thread hands each over unwalked. It
    waits only when it clears that table again, a vblank later, or when a transfer
    would write the pages of packets not walked yet;
  - the picture and the sound to the firmware (`tpm_video`, `tpm_audio`), and a
    status line for the log (`tpm_report`).
- Drawing: a list is drawn from front to back, each solid pixel once, then the
  see-through things over it. The picture is the same to the last bit, for less
  than half of the instructions. The rows are drawn in bands of 16, which both
  CPUs take.
- Code: the translated code (583 KB, and 480 KB of tables to find it by) is
  in the core's `.bss`, so it is at the same address in every run, as save
  states need, and goes back to the heap with the core when the game quits.
- Guest RAM is there too, at `0x4A200000`: the game's pointers are the P4's,
  so it must be at a multiple of 2 MB, in the first 4 MB of the core's window
  (the game keeps addresses in 24 bits, and in 22). It is first in the link;
  what is between the core's image and there (1.6 MB) is not used.
- Time: emulated time advances with the work done and never runs ahead of
  the wall clock; when the board is slower the game runs slower (jumping the
  clock made libetc's VSync time out).
- Memory: the runtime's statics (between `sdk/tpm_statics_begin.c` and
  `_end.c` in the link) are put back before every launch; VRAM,
  the SPU and the GPU queue come from the core's scratch block (the
  firmware's ROM buffer) and go back to it when the game quits.
- Disc reads go through a 32-sector read-ahead.
- Pads: the HAL's merged gamepad, face buttons by position (the HAL's B is
  south): B = cross, A = circle, Y = square, X = triangle, L/R = L1/R1.
- Movies play at full speed (15 fps, the game thread ~80% busy) with their
  XA audio; `CONFIG_TPM_MOVIES` turns them off, and builds with
  `CONFIG_TPM_AUTOPRESS` skip them, for the scripted timeline.
- Memory card: the game's own saves (pause menu: Save Game; title: Load
  Game) go to `/sdcard/saves/tpm_card1.mcd`, a raw 128 KB card image as PC
  emulators use (DuckStation, ePSXe, ...), made the first time the game
  looks. Unlike save states they load into any build of the core.
- Frameskip (`CONFIG_TPM_FRAMESKIP`, default 2): when the game is ahead of
  the GPU, the worker leaves up to that many frames in a row undrawn, so
  the game keeps its pace instead of running in slow motion.
- The pause menu pauses the game at its next loop back-edge. Save states
  hold guest RAM, VRAM, the SPU, the CPU / GTE / hardware state and the
  runtime's live statics, and load only into the build of the core that
  wrote them (the memory card is for keeping progress across updates). A
  firmware update usually leaves them usable: the game's arena is at a full
  megabyte, which moves only when the firmware's own memory grows past one.
  Without room for the game's arena (a scratch block too small, and no
  PSRAM block that big) the game still runs, without save states.

Where the time goes: the drawing on CPU 1 is the limit in most levels, and the
game's thread leaves the helper some of CPU 0. What brought
it from 13 to 15 drawn frames a second to 28 and more, in December 2026: drawing
front to back, both CPUs drawing, and narrow bands that stay in the L2 cache. The rasterizer sets triangles up in the console's own arithmetic
(psyz, the model Mednafen and DuckStation document). The frame's clear only fills
what the list has left uncovered. Its conversion for the panel runs on the vector
unit (PIE).

### Bring-up aids (menuconfig, "Test:" options)

- `CONFIG_TAB5_EMU_AUTOSTART_DELAY_MS` + `CONFIG_TAB5_EMU_AUTOSTART_MATCH`
  (main): launch the game whose name or path matches, e.g. `tpm/`.
- `CONFIG_TPM_AUTOPRESS`: scripted pad presses by vblank, e.g.
  `300:cross,600:cross,900:start,1200:cross,1500:cross` reaches the first
  level.
- `CONFIG_TPM_SERIAL_SCREENSHOT_SECONDS`: half-resolution screenshots on the
  console (`tools/serial_screenshots.py log out/` makes PNGs; printing
  stalls core 1 for a few seconds each time);
  `CONFIG_TPM_SERIAL_FULL_SHOT_VBLANK`: all of VRAM once.
- `CONFIG_TPM_GPU_TRACE_VBLANK`: the GPU state commands of one frame, to
  diff against the desktop runner's `--gpu-trace N` (the emulated timeline
  is deterministic: the same presses give the same frames).
- `CONFIG_TPM_PROFILE_VBLANK`: 8000 PC samples of the game thread, printed
  as `TPMPROF pc ra` for addr2line.
- A status line every 5 s: vblanks, frames presented, the game's frame rate,
  and the game thread's time split.
