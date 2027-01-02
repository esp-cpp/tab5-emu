# Architecture

How tab5-emu works, from power-on to a game on the screen. It is for anyone
who wants to change something here, or who is curious how a small RISC-V chip
runs a Super Nintendo or Metal Gear Solid.

- This page: the whole system, and what every game has in common.
- [CORES.md](CORES.md): the game cores, how one is loaded, what each does, and
  how to add one.
- [PLAYSTATION.md](PLAYSTATION.md): Metal Gear Solid and The Phantom Menace.
- [USB-LINK.md](USB-LINK.md): the USB link, firmware updates and the web console.
- [PLAN.md](PLAN.md): the project's early plan and history (Jedi Knight's port).

**Contents:**
[The big picture](#the-big-picture) ·
[From power-on to the launcher](#from-power-on-to-the-launcher) ·
[The main loop](#the-main-loop) ·
[Two CPUs](#two-cpus) ·
[A frame's way to the screen](#a-frames-way-to-the-screen) ·
[Sound](#sound) ·
[Input](#input) ·
[Memory](#memory) ·
[Saves](#saves) ·
[When something hangs or crashes](#when-something-hangs-or-crashes) ·
[Build and release](#build-and-release) ·
[Where to look](#where-to-look)

Two words that are easy to mix up: a **core** here is always a game core, the
emulator or native port that runs a game. The chip's two processors are called
**CPU 0** and **CPU 1**.

## The big picture

The firmware in the flash is small, about 2.5 MB, and has no emulator in it. It
has the launcher, the pause menu, the hardware and the USB link. The emulators
and ports are separate files on the SD card, and only the one that plays the
current game is in memory. What the firmware knows of a console is a name, its
file types, a touch pad and which core plays it.

```mermaid
flowchart LR
    pc["Web console,<br/>emulink"]
    subgraph fw["Firmware, in the flash"]
        link["USB link"]
        ui["Launcher,<br/>pause menu"]
        main["Main loop,<br/>core loader"]
        hal["Hardware layer:<br/>Tab5Emu, on espp<br/>and ESP-IDF"]
    end
    subgraph psram["In PSRAM while it plays"]
        core["The game's core"]
    end
    subgraph card["microSD card"]
        corefiles["cores/*.core"]
        games["games, boxart,<br/>saves, settings"]
    end
    pc <-- "USB-C" --> link --> main
    ui -- "Play" --> main
    main --> hal
    main <-- "versioned<br/>API" --> core
    corefiles -- "load" --> core
    games <--> core
```

Three ideas shape the rest:

- **One game at a time.** Starting a game loads its core, and quitting gives
  all of its memory back. Nothing of a console stays in memory while another
  one plays.
- **A narrow, versioned border.** A core calls the firmware only through the
  [emulator SDK](https://github.com/esp-cpp/emu-sdk)'s API, by name. So a core
  file runs on any firmware with that API version, and either side can be
  updated without the other.
- **One hardware layer.** Everything that touches the board is in `Tab5Emu`.
  Its interface mirrors `BoxEmu` of the sister project
  [esp-box-emu](https://github.com/esp-cpp/esp-box-emu), so that shared parts such
  as the USB link build for both.

## From power-on to the launcher

`app_main()` ([main/main.cpp](../main/main.cpp)) brings the parts up one after
the other. A start takes about ten seconds.

```mermaid
flowchart TB
    boot["Bootloader picks the slot,<br/>app_main() turns the<br/>start-up watchdog on"]
    board["Display, touch, BOOT button"]
    sd["SD card, sound, battery"]
    inp["Input, USB host, video task,<br/>big memory blocks reserved"]
    set["Settings, then the launcher,<br/>which reads metadata.csv"]
    usb["USB device:<br/>console, link, drive"]
    valid["Firmware marked good,<br/>start-up watchdog off"]
    loop["Main loop"]
    boot --> board --> sd --> inp --> set --> usb --> valid --> loop
```

- **The order matters for memory.** Blocks that must be in one piece are taken
  before anything can split the heap, such as the 6 MB ROM arena. And what a game
  makes for itself goes when it ends: a few bytes that stayed would leave the
  next game a heap in two halves.
- **The start and the main loop are two tasks.** One that writes the flash needs
  its stack in internal RAM, and the main loop needs a big one. So the loop has a
  task with its stack in PSRAM, and the start's small one ends when the firmware
  is marked good.
- **Only display, touch and video are essential.** Without a card, sound or USB
  the start goes on with a warning in the log.
- **A new firmware proves itself here.** After an update, the bootloader goes
  back to the old firmware unless the new one reaches "marked good". That
  needs a working USB device too: without it no later update could repair the
  Tab5.

## The main loop

The main loop starts and ends games and runs the one that plays. Whoever else
wants something from a game, such as a `launch` over USB, puts the request in a
queue (`MainQueue`) that this loop empties.

```mermaid
flowchart TB
    L["Launcher"]
    S["Starting"]
    P["Playing"]
    M["Paused"]
    L -- "Play" --> S
    S -- "cannot start:<br/>says why" --> L
    S -- "game started" --> P
    P -- "BOOT, top right corner,<br/>Select + Start" --> M
    M -- "Resume, Reset" --> P
    M -- "Quit" --> L
    P -- "game over" --> L
```

While the launcher shows, a timer redraws it every 16 ms and the main loop only
waits for a choice. While a game runs, the launcher's timer is stopped, so LVGL
(the GUI library) costs nothing.

Starting a game, step by step:

```mermaid
sequenceDiagram
    participant L as Launcher
    participant M as Main loop
    participant H as Core loader
    participant C as Core
    L->>M: Play (rom_path, platform)
    M->>L: pause()
    M->>H: load("/sdcard/cores/snes.core")
    Note over H: read, check, link, map
    H->>C: entry point
    C-->>H: CoreInfo: name, picture size, memory wanted
    Note over M: reserve the scratch block,<br/>open the core's settings
    M->>C: start(LaunchInfo)
    M->>C: run(), the first time
    opt "Resume last save" is on and there is a state
        M->>C: pause, load_state(path), go on
    end
    loop until Quit
        M->>C: run()
        Note over M: menu wanted?<br/>requests from USB?
    end
    M->>C: stop()
    M->>H: unload()
    M->>L: resume()
```

In the code, the game is a `Cart` ([main/cart.hpp](../main/cart.hpp)): the pause
menu, the save slots and their screenshots, video scaling. `SdkCart`
([main/sdk_cart.hpp](../main/sdk_cart.hpp)) is the one that drives a core file.
`make_cart()` ([main/carts.hpp](../main/carts.hpp)) starts the core that
`cores.csv` names for the game's file: the firmware's table
([rom_info](../components/rom_info/cores.csv)) and the player's own on the card.

## Two CPUs

The chip has two RISC-V CPUs at 360 MHz. The rule of thumb: **the game's own
code runs on CPU 0; what shows it and plays it runs on CPU 1.** A core that
needs more moves part of its emulation to CPU 1 as well
([CORES.md](CORES.md#what-runs-where)).

```mermaid
flowchart LR
    subgraph c0["CPU 0"]
        direction TB
        mainT["20: main loop<br/>and the simple cores"]
        game0["the bigger cores'<br/>own game task"]
        mainT ~~~ game0
    end
    subgraph c1["CPU 1"]
        direction TB
        usbh["21: USB host, USB device"]
        video["20: video task, sound output"]
        game1["the cores' helpers<br/>(sound chips, mixing, drawing)"]
        dev["5: requests from the USB link"]
        usbh ~~~ video ~~~ game1 ~~~ dev
    end
    c0 -- "frames, sound,<br/>work to share" --> c1
```

The numbers are FreeRTOS priorities: a higher one interrupts a lower one. A core
chooses those of its own tasks. Touch and the BOOT button (21) are not tied to a
CPU and run where there is room. Input and USB are above the games on purpose.
They only wake for an event, and are done in a millisecond or less. Below a busy
game, touches came late and USB gamepads dropped out.

There is no task watchdog: a game may keep a CPU busy for as long as it likes.
What catches a real hang is [below](#when-something-hangs-or-crashes).

## A frame's way to the screen

The panel is 720x1280, portrait, and the Tab5 is held sideways. So every frame
has to be converted, scaled and turned by 90 degrees. The chip's 2D engine, the
PPA, does the scaling and turning.

```mermaid
flowchart TB
    frame["The core's frame, in PSRAM<br/>16-bit colour, or 8-bit with a palette"]
    slot["Slot for one frame, taken by<br/>the video task on CPU 1"]
    extra["Palette, HUD layer"]
    tile["8-bit: converted strip by strip,<br/>in 2 x 16 KB of internal RAM"]
    ppa["PPA: scales and rotates"]
    pads["PPA: lays the touch controls over it,<br/>where they cover the picture"]
    fb["Panel frame buffer, 720x1280, in PSRAM"]
    lcd["5-inch panel (MIPI-DSI)"]
    frame -- "push_frame()" --> slot
    slot -- "16-bit: as it is" --> ppa
    slot --> tile
    extra --> tile
    tile --> ppa --> fb
    ppa --> pads --> fb
    fb -- "read all the time" --> lcd
```

1. The core calls `push_frame()`, which puts a pointer in a slot for one frame.
   If the last one has not been taken yet, it is replaced: a game that is
   faster than the display loses frames, and does not wait for it.
2. A frame in 16-bit colour is ready for the PPA. One with a palette, or with a HUD
   layer, is converted first, in strips of 16 KB. There are two buffers for them in
   internal RAM, which both the CPU and the PPA reach quickly: the CPU fills one
   while the PPA empties the other. (A game with a palette gets them when it sets
   it, while there is internal RAM in one piece.)
3. The PPA scales and rotates the frame or the strip straight into the panel's
   frame buffer. Scales are multiples of 1/16, because that is what the PPA can do.

Some consequences:

- **There is a single panel buffer, and the panel reads it all the time.** So
  each pixel is written once per frame, finished. Drawing the touch controls over
  the picture afterwards would flicker. So the parts of the picture under them
  take a detour: scaled into a buffer, and from there to the panel with the
  controls laid over them, which the PPA does too. The controls are drawn for that
  once, and again when one is pressed. Beside the picture, they are drawn into the
  panel buffer only when they change.
- **Video scaling** (original, fit, fill) is only a different target size for
  the PPA and costs the game nothing.
- **When the picture changes its size or place**, the video task clears the
  panel first, so nothing of the old picture is left around the new one.
- **A HUD layer** (Jedi Knight): an 8-bit picture with a transparent colour,
  sharper than the 3D view under it.
- **The PPA also fills rectangles** for the PlayStation games (`fill16()`). It is
  tried out on first use, and the CPU does the work if the result is not exact.

LVGL (launcher, pause menu) draws into the same panel buffer, but never at the
same time as a game.

## Sound

```mermaid
flowchart LR
    chip["The core's sound,<br/>at its own rate"] -- "play()" --> rs["Resampler<br/>to 48 kHz"]
    rs --> q["Queue and output<br/>task, CPU 1"] --> dac["Codec: speaker,<br/>headphones"]
```

The codec always runs at 48 kHz, and `play_audio()` resamples whatever rate the
core makes. When the queue is full it waits a little. That is also how several
cores keep their pace: the sound sets the speed. In the emulators' unlocked mode
(X) it never waits.

## Input

For a game, all sources end in one gamepad state, so a core does not need to know
what the player is holding. One that can do more with a keyboard, a mouse or
analog sticks may ask for them.

```mermaid
flowchart LR
    t["Touch screen"]
    subgraph usbA["USB-A port, hubs too"]
        pads["Gamepads:<br/>HID, Switch Pro, Xbox"]
        kb["Keyboard, mouse"]
    end
    rem["USB link: emulink,<br/>web console"]
    tc["Touch controls: the console's<br/>pad, or the game's own"]
    pad["Merged gamepad state, and<br/>presses since the last look"]
    core["Core"]
    t --> tc --> pad
    pads --> pad
    kb -- "as a pad" --> pad
    rem --> pad
    pad --> core
    kb -- "keys, motion" --> core
    pads -- "sticks" --> core
```

- **HID devices** are decoded by their report descriptors, so any standard one
  works. Switch Pro and Xbox controllers have protocols of their own, and ESPP has
  drivers for them.
- **The launcher and the pause menu** take the same devices, as keys, and the
  touch screen as a pointer.
- **Short taps** can be caught. Presses on the touch screen and on gamepads are
  latched where they arrive, and `buttons_latched()` hands a core each press since
  it last asked. PICO-8 uses it, because its games look only 30 times a second.
- **Touch controls** ([touch_controls.hpp](../components/tab5-emu/include/touch_controls.hpp))
  have three modes: the console's virtual pad, a layout of the game's own (Jedi
  Knight's and Quake's sticks), or a pointer (ScummVM). They disappear while a
  USB pad or keyboard is plugged in.
- **The pause menu** can always be opened: the BOOT button, the top right
  corner, Select + Start or a pad's home button.

## Memory

| | Size | Used for |
|---|---|---|
| Flash | 16 MB | bootloader, two emulator slots of 7.875 MB, core dump |
| Internal RAM | 768 KB, of which 512 KB are the L2 cache | tasks' control blocks, DMA buffers, the frames' strips, cores' hottest code and data |
| PSRAM | 32 MB | everything else |

PSRAM is the big one, but it is reached through the caches, and what the CPUs wait
for in the bigger cores is mostly the L2 cache. So that is as big as the chip
allows, and little internal RAM is left: about 45 KB in the launcher. A plain
`malloc()` or `new` goes to PSRAM whatever its size, tasks have their stacks
there unless they write the flash, and code that needs internal or DMA memory asks
for it explicitly.

```mermaid
flowchart TB
    subgraph va["PSRAM as the CPUs see it"]
        direction TB
        subgraph heap["0x48000000 to 0x4A000000: the 32 MB heap"]
            direction LR
            fixed["Fixed at boot:<br/>panel buffer 1.8 MB,<br/>launcher code and data"]
            arena["ROM arena<br/>6 MB"]
            free["Free: about 23 MB<br/>in the launcher"]
        end
        window["0x4A000000 to 0x4B000000: the core window<br/>(the running core's pages, mapped a second time)"]
    end
    free -. "pages for the core" .-> window
```

- **The core window** is a range of addresses that nothing else uses. The
  core's memory comes from the heap wherever there is room, in several pieces if
  there is no room for it in one, and is then mapped at the window, piece after
  piece. So a core's code and data are at the same addresses every time, which save
  states of the PlayStation games depend on. (What a game asks for as one block, the
  scratch block below, must still be in one piece.)
- **The ROM arena** is one block of about 6 MB, reserved at boot, because
  later the heap may have no piece that big. SNES keeps its ROM in it, Jedi
  Knight its heap, the PlayStation games most of their console's memory.
- **The scratch block.** A core that reads its own files says how much memory
  it wants for them (`CoreInfo::scratch_bytes`, 4 MB if it says nothing). It
  gets the ROM arena if that is big enough, or else a block of the heap. If the
  heap has no such block, it gets the largest there is, down to 4 MB.
- **LVGL's small blocks** have a heap of their own, 384 KB. A block of the user
  interface that is made while a game has its memory lies behind the game's, and
  stays there when the game is gone: one of 12 bytes once left the next game
  13 MB in one piece, where there had been 22.
- **Other small blocks** have one too (`small_heap.cpp`, 512 KB): from the end of
  the start on, blocks of up to 4 KB that would be in PSRAM are taken from it,
  however they are asked for. So what is made during a game and stays (the USB
  driver's data about a gamepad plugged in then, for example) is not in the
  middle of the free PSRAM. Dark Forces needs the most of it, 350 KB.
- **Fast sections.** A core can ask for its innermost loops and tables to be in
  internal RAM. They go there if there is room, or stay in PSRAM: the core
  works either way.
- **Memory protection is off** (`CONFIG_ESP_SYSTEM_MEMPROT=n`), because cores
  and recompiled code run from PSRAM.

One trap is worth knowing: the chip's internal heap also hands out the
low-power RAM (LP SRAM), which is several times slower. After a few games, a
task's stack could land there. So most tasks that are created for a game ask for
a stack in PSRAM, and the SDK gives the others LP SRAM only when nothing else is
left.

## Saves

There are three kinds of save, and they last for different times:

| | Where | Written by | Loads in |
|---|---|---|---|
| **Save state** (pause menu, 6 slots) | `saves/<ROM's name>_<slot>_<core>.sav`, for example `smw_0_snes.sav`, and its picture, `.sav.bin` | the core | see below |
| **Memory card** (PlayStation games) | `saves/mgs_card1.mcd`, `saves/tpm_card1.mcd` | the game itself | any version, and PC emulators |
| **The game's own files** | its folder: Jedi Knight's `player/`, PICO-8's `cdata/` | the game itself | any version |

What a save state holds depends on the core:

| Cores | The state is | After a new version of the core |
|---|---|---|
| Emulators | the emulated console's memory and chips | meant to load |
| Jedi Knight, Quake, Doom, Dark Forces, ScummVM | the engine's own saved game | meant to load |
| Metal Gear Solid, The Phantom Menace | the memory of the running program, addresses and all | **refused**: use the memory card to keep progress. The same sources give the same core, wherever they are built, so a state outlives any update that leaves the core's sources, tools and settings as they were. A firmware update can have the same effect as a new core, if it moves the ROM arena |
| PC | no slots: the PC is kept when it is quit ([below](#a-pc-that-goes-on)) | goes on, unless a device's state has changed: then a start from the beginning |

States survive a restart of the game and of the Tab5. If a game has a state,
the launcher loads the last one used by itself ("Resume last save"). A core can
refuse a state, and the player is told why:

```mermaid
flowchart TB
    start["Game starts"] --> has{"A state in the<br/>last slot used?"}
    has -- no --> begin["From the beginning"]
    has -- yes --> try{"Core accepts it?"}
    try -- yes --> play["Goes on where it was"]
    try -- no --> who{"Started by<br/>the player?"}
    who -- yes --> menu["Pause menu opens with the reason.<br/>Next time from the beginning"]
    who -- "no, over USB" --> begin2["From the beginning. The slot<br/>stays the one to try next time"]
```

The reason comes from the core (`Core::state_error()`, SDK 1.13), or is a
general sentence if the core gives none. How carefully a state is checked is up to
the core. The PlayStation games compare version, addresses and size before they
touch anything. Several of the small emulators take any file they can open, and
report it as loaded.

The settings, the last game and each game's last slot are in `settings.bin`
([settings.hpp](../components/settings/include/settings.hpp)), which has a
version and is converted when a new firmware needs more fields.

### A PC that goes on

The PC's state is not only its memory. Windows has files open and half of its disk
in its cache, so a state from yesterday with today's disk would destroy the disk.
Therefore the core keeps the two together itself
([pc_keep.c](../components/pc/sdk/pc_keep.c)):

```mermaid
flowchart TB
    quit["Quit: memory and devices<br/>into the older of two files"] --> point["A point in &lt;image&gt;.old:<br/>the disk belongs to that file"]
    point --> next{"Next start:<br/>newest file fine,<br/>disk not touched since?"}
    next -- yes --> go["Goes on"]
    next -- "file damaged" --> older["The file before, and the<br/>disk put back to its point"] --> go
    next -- "disk went on:<br/>a sudden end" --> cold["A start from the beginning<br/>(or back, if the player chose that)"]
```

- **`<image>.old`** has what a piece of 32 KB had before it was written for the first
  time since the last point. It is written, with a checksum, before the image is. So
  the image can go back to the last two ends of a session, and to its last
  shutdown, and that also holds when the power goes in the middle of any write
  ([diskundo.h](https://github.com/esp-cpp/tiny386/blob/esp32p4/diskundo.h)). A
  piece costs 8 ms, once.
- **No write without that record.** If the card doesn't take it, the points are made
  void first; if it doesn't take that either, the image isn't written. An image that
  others changed is known by its size, its time and the sums of its first 1 MB, where
  a FAT16 disk has its file allocation table.
- **Writes wait in memory,** up to 256 KB of them, and the other CPU puts them on the
  card while the PC goes on. They go there one by one, in their order, each with its
  record first. So after a power cut the disk is as if the power had gone a moment
  earlier. A read has what waits on top of what the card has. A write that the card
  doesn't take stays the first in the queue and is tried again every second; the PC's
  next write fails meanwhile. At the end of a session all of them are on the card
  before the point is made, or there is none
  ([ide.c](https://github.com/esp-cpp/tiny386/blob/esp32p4/ide.c), `IDE_WRITE_BEHIND_KB`).
- **The files** hold no addresses: each device writes its fields by itself
  ([snapshot.h](https://github.com/esp-cpp/tiny386/blob/esp32p4/snapshot.h)). A new
  build of the core reads them, as long as no device's fields have changed. The memory
  is read first, then the devices' part is checked as a whole. Only then does it go
  into the machine; otherwise the memory is cleared, and the PC starts from the
  beginning.
- **All of it is tested in QEMU:** a machine that went on must end like the one that never
  stopped, to the last bit of its memory, picture and disk; and the power is cut in the
  middle of thousands of writes, or the card made to fail
  ([rv32bench](https://github.com/esp-cpp/tiny386/tree/esp32p4/rv32bench): `snaptest.sh`,
  `undotest.sh`; `behindtest.sh` and `behindsmp.sh` for the writes that wait, with two
  threads, one after the other and at the same time). The decisions, when to go on, when to go back, are tested with a
  machine that knows its disk's sum, over thousands of sessions
  ([keeptest.sh](../components/pc/sdk/test/keeptest.sh)).

## When something hangs or crashes

The aim is that nobody has to take the battery out of a dead Tab5.

```mermaid
flowchart TB
    S["Starting up"]
    R["Running"]
    X["Restarting"]
    S -- "launcher is up" --> R
    S -- "no progress:<br/>reset, once" --> S
    R -- "crash, or CPU stuck:<br/>core dump first" --> X
    R -- "update, or reboot<br/>over USB" --> X
    X -- "at once, or<br/>by a reset" --> S
```

- **While running**, the interrupt watchdog notices a CPU that takes no timer
  tick for 5 seconds. It writes a core dump and restarts. If the CPU does not
  even take that interrupt, the chip is reset without a dump. A game in an
  endless loop of its own is not caught, because the timer goes on. The USB link
  usually still answers then, and `emulink reboot` ends it.
- **While starting or restarting**, the always-on (RTC) watchdog guards the
  steps ([boot_guard.hpp](../main/boot_guard.hpp)): 60 seconds for each step of a
  start (180 for the SD card), 10 for a restart. It measures the lack of progress, not the length of the
  start, because a big card may take minutes.
  It never causes a loop: the start after such a reset is not watched.
- **A restart resets the whole chip.** ESP-IDF's own leaves the USB controllers
  running, and they would go on writing to the RAM the next firmware uses. After
  an update to a firmware with other things in those places, it did not start.
- **Core dumps** go to their own flash partition. The next start prints a short
  crash report on the console, and `emulink coredump` fetches the dump.
- **After a game**, the firmware ends the tasks and frees the threads, locks
  and semaphores a core left behind, before it unmaps the core.
- **A game that cannot start** is not a crash: the launcher shows the reason,
  and `emulink launch` fails with the same words.

## Build and release

One `idf.py build` makes the firmware and all core files. Each core is a CMake
project of its own, built against the SDK and never linked with the firmware.

```mermaid
flowchart TB
    src["Firmware sources"] --> idf["idf.py build"]
    sdks["Cores: components/*/sdk"] --> mk["emu-sdk: compile,<br/>mkcore.py links"]
    idf --> bin["tab5-emu.bin, bootloader,<br/>partition table"]
    mk --> cores["build/cores/*.core<br/>and cores.json"]
    bin --> ci["CI: firmware-binaries.zip"]
    cores --> ci
    ci -- "main, releases" --> pages["GitHub Pages:<br/>web console and newest build"]
    ci -- "releases" --> rel["GitHub release:<br/>firmware-binaries.zip, programmers"]
    pages -- "Update firmware,<br/>Full flash" --> tab5["Tab5"]
    rel -- "programmer" --> tab5
    bin -- "idf.py flash,<br/>emulink ota" --> tab5
    cores -- "emulink cores" --> tab5
```

- **After linking**, two scripts finish the firmware. LVGL and the launcher's
  code run from PSRAM, which the bootloader cannot fill. So their bytes are
  stored in the flash image, and copied to PSRAM at every start
  ([post_link.py](../tools/post_link.py),
  [ext_ram_data_image.py](../tools/ext_ram_data_image.py)).
- **`cores.json`** lists each core file with its size and the hash of its
  header, so that only the files that changed need to be copied.
- **CI** builds every pull request, `main` after a merge, and every release. Each
  green build of `main` or of a release is published for the web console's Update
  firmware and Full flash. A release also gets `firmware-binaries.zip` (the
  firmware and the cores) and a programmer for Windows, macOS and Linux.

## Where to look

| To change | Look in |
|---|---|
| The start, the main loop | [main/main.cpp](../main/main.cpp) |
| Pause, save slots, resume, reasons shown | [main/cart.hpp](../main/cart.hpp) |
| Which core plays which file | [cores.csv](../components/rom_info/cores.csv), [rom_info.cpp](../components/rom_info/src/rom_info.cpp), [main/carts.hpp](../main/carts.hpp) |
| What a core can call | [emu-sdk's sdk.hpp](https://github.com/esp-cpp/emu-sdk/blob/main/include/emu/sdk.hpp), [main/sdk_host.cpp](../main/sdk_host.cpp) |
| Loading a core | [emu-sdk's loader.cpp](https://github.com/esp-cpp/emu-sdk/blob/main/host/loader.cpp) |
| Video, sound, memory blocks, input merging | [tab5-emu.cpp](../components/tab5-emu/src/tab5-emu.cpp) |
| Touch controls | [touch_overlay.cpp](../components/tab5-emu/src/touch_overlay.cpp), [main/touch_gamepads.hpp](../main/touch_gamepads.hpp) |
| USB gamepads, keyboards, mice | [usb_hid.cpp](../components/tab5-emu/src/usb_hid.cpp) |
| The launcher's and the pause menu's look | [emu-ui](https://github.com/esp-cpp/emu-ui) |
| The USB link, `emulink`, the web console | [emulink](https://github.com/esp-cpp/emulink) |
| Settings of the chip and ESP-IDF, with reasons | [sdkconfig.defaults](../sdkconfig.defaults) |
