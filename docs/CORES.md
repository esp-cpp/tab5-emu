# Game cores

A game core is the emulator or native port that runs a game. Each one is a file
on the SD card (`/sdcard/cores/snes.core`), built apart from the firmware
against the [emulator SDK](https://github.com/esp-cpp/emu-sdk). This page
describes how they are used here. The SDK's own README has the API's rules and
history.

**Contents:**
[The border between firmware and core](#the-border-between-firmware-and-core) ·
[What is in a core file](#what-is-in-a-core-file) ·
[Loading](#loading) ·
[The cores](#the-cores) ·
[What runs where](#what-runs-where) ·
[Recompilers](#recompilers) ·
[Adding a core](#adding-a-core)

## The border between firmware and core

The two sides know little of each other. The firmware sees a class with a few
functions. The core sees services, grouped by namespace.

```mermaid
flowchart TB
    cart["Firmware: SdkCart<br/>pause menu, save slots, video scaling"]
    subgraph cf["snes.core"]
        api["Class emu::sdk::Core"]
        glue["Glue"]
        emu["The emulator"]
        api --> glue --> emu
    end
    svc["Firmware: the SDK's services<br/>video, audio, input, memory, task, sync,<br/>timer, settings, stats, console, host"]
    libc["Firmware: C library<br/>files, heap, time, threads"]
    cart -- "start, run, paused, frame, reset, stop,<br/>save_state, load_state, state_error" --> api
    glue -- "push_frame, play,<br/>buttons, alloc, ..." --> svc
    emu -- "fopen, malloc, ..." --> libc
```

- **What the firmware calls** is `emu::sdk::Core`. `run()` is called over and
  over: it plays one frame, or only looks after the tasks the core has started.
- **What the core calls** is found by name when it is loaded. Everything else a
  core needs, it brings along: string functions, maths, C++ containers.
- **Older glue code still works.** The cores shared with esp-box-emu were
  written against its `BoxEmu` class and FreeRTOS. The SDK's `compat/` layer has
  the same calls on top of the services.

A core also describes itself (`CoreInfo`): its picture's size, how much memory
it wants for its files, and settings of its own. The pause menu shows those
settings, and the firmware keeps the player's choices in
`core_settings/<core>.txt`, for each game where that makes sense.

## What is in a core file

| Part | What |
|---|---|
| Header, 512 bytes | the chip, the SDK version, sizes, checksums, the core's version |
| Image | code and data, linked for address 0x4A000000 |
| Fast code and data | what should be in internal RAM |
| Relocations | where the fast parts are referred to |

The image needs no relocation, because it always runs at the same address. Only
the fast parts move, since nobody knows beforehand where internal RAM will be
free.

## Loading

```mermaid
flowchart TB
    a{"Header: right chip,<br/>format, SDK version?"}
    c["Read the file, about 14 MB/s:<br/>fast parts to internal RAM,<br/>the rest to PSRAM"]
    e{"Checksums<br/>right?"}
    g{"All imports known<br/>to this firmware?"}
    k["Adjust references to the fast parts,<br/>map the pages at 0x4A000000"]
    l["Entry point: static constructors,<br/>returns CoreInfo"]
    x["Refused: the launcher<br/>shows the reason"]
    a -- yes --> c --> e -- yes --> g -- yes --> k --> l
    a -- no --> x
    e -- no --> x
    g -- no --> x
```

- **Imports go through small stubs.** Each is three instructions that jump to
  an address the loader has filled in.
- **A core runs on any firmware with its SDK version or a later one** of the
  same major version. A newer core on an older firmware is refused, with words
  that say what to update. So after an SDK update the firmware goes first, then
  the cores.
- **The pages may come from several blocks of the heap.** If there is no block for
  all of a core, the loader takes the largest one and goes on with the rest. Mapped,
  the pieces follow each other, and the core does not notice. On the ESP32-S3, which
  has far less memory, one small block left in the middle of it was enough to keep
  Metal Gear Solid from starting.
- **Whole megabytes are mapped**, even for a small core. The P4 fetches
  instructions ahead, and a fetch from an unmapped page is an error it does not
  forgive.
- **Unloading** calls `stop()`, runs the static destructors, cleans up what was
  left behind and returns the memory.

## The cores

| Core | Engine | On the card | Scratch block |
|---|---|---|---|
| `nes` | nofrendo | 95 KB | the ROM is read by the firmware |
| `gb`, `gbc` | gnuboy | 65 KB each | the same |
| `sms`, `gg` | SMS Plus | 0.8 MB each | the same |
| `genesis` | gwenesis | 0.8 MB | the same |
| `32x` | PicoDrive | 0.7 MB | 4 MB: ROM |
| `snes` | snes9x2005 | 0.7 MB | 6 MB: ROM |
| `gba` | gpSP | 0.9 MB | 6 MB: a cache of the ROM's pages |
| `msx` | fMSX | 0.3 MB | 4 MB: its main memory pool |
| `pico8` | femto8 | 0.3 MB | not used |
| `doom` | PrBoom | 0.5 MB | 4 MB: its main memory pool |
| `darkforces` | The Force Engine | 0.6 MB | 4 MB: all it allocates |
| `scummvm` | ScummVM | 3.3 MB | 8 MB: the running game's memory |
| `jk` | OpenJKDF2 | 1.0 MB | 6 MB: the engine's heap, which goes on in the firmware's when full |
| `quake` | quakegeneric (WinQuake) | 0.3 MB | 12 MB: Quake's hunk |
| `pc` | tiny386 | 0.8 MB | 18 MB: the PC's RAM, video RAM and code |
| `mgs` | mgs_reversing, psyz | 1.3 MB | 6 MB: the console's memory |
| `tpm` | tpm-decomp, psyz | 0.7 MB | 6 MB: video memory, sound, drawing queue (the console's RAM is in the core itself) |

The last two have [a page of their own](PLAYSTATION.md). The sources are in
`components/`, mostly under the core's name (`gb` is in `gbc`, `gg` in `sms`, `32x`
in `picodrive`). The cores shared with esp-box-emu are submodules with their own
`sdk/` folder. The others have `components/<name>/sdk` in this repository.

## What runs where

What a core does on its own CPU decides how fast it is. Simple consoles need
only one. For the others, the work is divided where the two halves have least to
say to each other:

| Core | CPU 0 | CPU 1 |
|---|---|---|
| `nes`, `gb`, `gbc`, `sms`, `gg`, `msx`, `gba` | everything | (the firmware's video and sound output) |
| `genesis` | 68000, picture | Z80 and the sound chips, a line at a time behind the 68000 |
| `snes` | main CPU and most of the picture | sound processor, and the first lines of each picture |
| `32x` | the two SH-2 processors | the Mega Drive: 68000, Z80, picture, sound |
| `pico8` | the cart's Lua and drawing | sound |
| `doom`, `darkforces` | the game | sound and music |
| `scummvm` | (the main loop only) | the engine and its mixer |
| `jk` | the engine | mixer, music decoder |
| `quake` | the engine | mixer, music decoder |
| `pc` | the machine: CPU, disk reads, timers | the VGA's picture, Sound Blaster, the recompiler, disk writes |
| `mgs`, `tpm` | the game, sound mixing | the PlayStation's drawing |

For the SNES, one frame looks like this:

```mermaid
sequenceDiagram
    participant S as CPU 0: main CPU, picture
    participant D as CPU 1: drawing helper
    participant A as CPU 1: sound processor
    participant V as CPU 1: video task
    S->>A: sound registers written, with their time
    Note over A: runs on its own. The main CPU waits<br/>only when it reads an answer
    S->>D: what the lines above the split are drawn from
    par
        D->>D: draws the lines above the split
    and
        S->>S: runs the game, draws the lines below
    end
    alt the helper is done in time
        S->>V: the finished frame
    else it is late
        S->>S: goes on with the next frame
        D->>V: the finished frame
    end
    Note over S,D: the split moves for the next frame,<br/>so that both are done together
```

The picture is the same as if one CPU had drawn it all. If the helper falls two
frames behind, the main CPU draws what is left of the old one first.

## Recompilers

An interpreter looks at each instruction of the old CPU again and again. A
recompiler translates a piece of the program once, into RISC-V code, and then
runs that. Five cores have one:

| Core | From | When |
|---|---|---|
| `gba` | ARM7 | the first time a piece of code runs |
| `32x` | SH-2, two of them | the first time a piece of code runs |
| `snes` | SuperFX (Star Fox, Yoshi's Island) | the first time a piece of code runs |
| `pc` | x86, as far as it knows the instructions | after a piece has run 32 times |
| `tpm` | MIPS, the whole program | once, when the game starts |

The first four work alike:

```mermaid
flowchart TB
    pc0["Next address of<br/>the old CPU"] --> known{"Translated<br/>already?"}
    known -- yes --> run["Run the RISC-V code"]
    known -- no --> tr["Read the block up to its jump,<br/>write RISC-V code for it"]
    tr --> sync["Make the CPU see it:<br/>write back the data cache,<br/>drop the instruction cache"]
    sync --> run
    run --> next{"Where to?"}
    next -- "a block we know:<br/>jump straight there" --> run
    next -- "elsewhere" --> pc0
    run -. "code was overwritten,<br/>or the memory is full" .-> drop["Drop blocks"]
    drop -.-> pc0
```

Code needs memory that is writable and executable at the same address. Most take
it from `memory::alloc_code()`. The PC uses its scratch block if there is room,
and The Phantom Menace has it in the core's own memory. `memory::sync_code()` does
the cache step.
What the recompiler cannot do, or not exactly, is left to the interpreter. The
interpreter also serves as the reference the translated code is tested against.

The PC's recompiler works on the other CPU. A block that has run 64 times goes into
a queue, as a copy, and is interpreted until its code is there. Only the machine's
own task puts code into a block, and only while no recompiled code runs. So
neither CPU has to wait for the other
([fast_jit_async.h](https://github.com/esp-cpp/tiny386/blob/esp32p4/fast/fast_jit_async.h)).
It saves less than it sounds: Golf's first hole is there 2 % sooner. The code
itself, and the memory it waits for, take far longer than making it.

The PC goes one step further with a few small loops of Windows 95 and Microsoft
Golf that it knows: the sound mixer's, the search for a palette's nearest colour,
the mouse pointer's drawing, a picture copied byte by byte, and some more. It
recognises them by their code and does their turns in C, with the same result in
memory and registers
([fast_known.h](https://github.com/esp-cpp/tiny386/blob/esp32p4/fast/fast_known.h)).
While Golf only plays its birds and wind, these loops were two thirds of all
instructions.

SimCity 2000 got something similar: for each building of its map it handed its
picture to Windows and took it back, to draw a sign that hardly any building has.
The core looks first whether there is a sign, and leaves Windows alone if not. And
it draws the buildings' pictures in C, which the game unpacks from pairs of bytes.
The map looks the same; zoomed out it scrolls by a step in 1.2 s instead of 2.8,
close up in 0.5 s, and a menu opens after 0.7 s instead of 2.2.

## Adding a core

The Quake core
([#87](https://github.com/esp-cpp/tab5-emu/pull/87)) is a good example to
follow: a C engine, some glue, and few changes to the firmware.

1. **The core's project**, `components/<name>/sdk/CMakeLists.txt`: call
   `emu_sdk_add_core(<name> SOURCES ...)`. Implement `emu::sdk::Core` in
   `<name>_core.cpp`, and end it with `EMU_SDK_CORE(info)`. It builds without
   the firmware, in seconds:

   ```sh
   cmake -S components/<name>/sdk -B build-core -G Ninja \
         -DEMU_SDK_DIR=$PWD/components/emu-sdk \
         -DCMAKE_TOOLCHAIN_FILE=$PWD/components/emu-sdk/cmake/toolchain-esp32p4.cmake
   cmake --build build-core
   ```

2. **The build**: `<NAME>_SDK_CORE`, `ENABLE_<NAME>` and the `sdk_cores` list in
   the top [CMakeLists.txt](../CMakeLists.txt). An engine that is a submodule
   also goes in the checkout step of
   [build.yml](../.github/workflows/build.yml).
3. **Its files**: a line in [cores.csv](../components/rom_info/cores.csv), and one
   for a new console. That one can also have its look in
   [emu-ui](https://github.com/esp-cpp/emu-ui) and its touch pad in
   [touch_gamepads.hpp](../main/touch_gamepads.hpp).
4. **What the firmware ships**: the core's size, in `sdk_core_files()` in
   [main/carts.hpp](../main/carts.hpp).

Steps 2 to 4 are for a core that ships with the firmware. **To try one, none of
them is needed:** `emulink cores build-core/<name>.core` copies the file to the
card, and a `cores.csv` there, next to `metadata.csv`, says what it plays
([README](../README.md#corescsv-which-core-plays-which-file)). That works on any
firmware whose API version is the core's or later.

Things that have cost time before:

- **Let go of everything in `stop()`.** An engine that expects its process to
  end never frees anything. Quake's and the PC's glue keep a list of all blocks
  for that.
- **Ask for stacks in PSRAM**, unless a task needs internal RAM
  ([why](ARCHITECTURE.md#memory)).
- **Return `false` from `load_state()`** for a file that is not a state of this
  core, before changing anything, and say why in `state_error()`. Otherwise the
  player is told that it was loaded.
- **Test states across a restart**, not only within one session, and check that
  the buttons still work after a state was loaded at the start: that happens
  before the game has set anything up.
- **Look at the panel, too.** A screenshot is the core's frame, before the PPA.
