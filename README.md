# tab5-emu

[![Release](https://img.shields.io/github/v/release/esp-cpp/tab5-emu?sort=semver)](https://github.com/esp-cpp/tab5-emu/releases)
[![Build](https://github.com/esp-cpp/tab5-emu/actions/workflows/build.yml/badge.svg)](https://github.com/esp-cpp/tab5-emu/actions/workflows/build.yml)
[![License](https://img.shields.io/github/license/esp-cpp/tab5-emu)](./LICENSE)
[![Platform: ESP32-P4](https://img.shields.io/badge/platform-ESP32--P4-red)](https://www.espressif.com/en/products/socs/esp32-p4)
[![Web console](https://img.shields.io/badge/web%20console-esp--cpp.github.io%2Ftab5--emu-blue)](https://esp-cpp.github.io/tab5-emu/)

> Retro games and native PC / PlayStation ports on the
> [M5Stack Tab5](https://docs.m5stack.com/en/core/Tab5), an ESP32-P4
> handheld with a 5" 1280x720 touch screen. Emulators from the NES to the
> Game Boy Advance, plus Metal Gear Solid, The Phantom Menace and Jedi
> Knight running natively, all from one launcher on a microSD card.

<p align="center">
  <img src="docs/images/highlights.webp" alt="Highlights, a minute and a half, filmed on the Tab5: the launcher, games of every console, the pause menu with its save slots, Doom, Dark Forces, Jedi Knight, The Phantom Menace, Metal Gear Solid, Monkey Island, the settings and a firmware update" width="80%">
</p>

> [!TIP]
> **Sister project: [esp-box-emu](https://github.com/esp-cpp/esp-box-emu)**,
> the same launcher, cores and web console on a 3D-printed Game Boy Color
> style handheld built around the ESP32-S3-BOX. The two share their
> emulator cores, web console and USB link as submodules, so a fix in one
> reaches the other. See [The esp-cpp handhelds](#the-esp-cpp-handhelds).

**Contents**

- [Highlights](#highlights)
- [What it plays](#what-it-plays)
- [Native ports](#native-ports): [Metal Gear Solid](#metal-gear-solid-natively), [The Phantom Menace](#star-wars-episode-i-the-phantom-menace-decompiled), [Jedi Knight](#star-wars-jedi-knight--dark-forces-ii)
- [Gallery](#gallery)
- [The launcher](#the-launcher)
- [Saves](#saves)
- [Web console](#web-console)
- [Hardware](#hardware)
- [Get started](#get-started): [SD card](#sd-card-layout), [build](#build)
- [Controls](#controls)
- [How it works](#how-it-works)
- [Development](#development)
- [The esp-cpp handhelds](#the-esp-cpp-handhelds)
- [License](#license)

## Highlights

- 🎮 **One firmware, every system**: NES, Super Nintendo,
  Game Boy / Color, Game Boy Advance, Master System, Game Gear, Genesis,
  Sega 32X, MSX, PICO-8, Doom, Dark Forces, ScummVM (Star Trek: 25th
  Anniversary, Myst, Rebel Assault I and II, Monkey Island 1 and 2, Fate of
  Atlantis), plus the native ports below.
  Each game picks its core from the ROM's
  file type, and games start from the launcher without a reboot.
- 🧠 **Native PlayStation and PC games**: Metal Gear Solid and The Phantom
  Menace from their decompilations, Jedi Knight through OpenJKDF2 and Quake
  through quakegeneric, running as C on the P4's two 360 MHz RISC-V cores. And
  a PC for Windows 95 games: tiny386, its x86 code recompiled to RISC-V as it
  runs.
- 🖼️ **Launcher with boxart**: games grouped by console in each console's
  colors, save counts, a console picker and filter, a settings panel, touch
  or gamepad.
- 💾 **Save states** for every console and port except the PC: the pause menu
  (BOOT button or the top-right corner) saves and loads slots with screenshots,
  and a game goes on from your last one when you start it again, also after the
  Tab5 was off. The PlayStation games keep their own memory-card saves too. When
  a state cannot be loaded or saved, the menu says why ([Saves](#saves)). A PC
  goes on where you quit it, in about 3 seconds ([how](#a-pc-goes-on-where-it-was)).
- 🌐 **Web console**: plug into a computer and Chrome or Edge offers a control
  panel to watch and play the screen, manage games and boxart, browse the
  SD card, change settings and update the firmware. Nothing to install.
- 🔌 **USB host**: keyboards, mice and gamepads on the USB-A port, through
  hubs, decoded from their HID report descriptors; Switch Pro and wired Xbox
  controllers too.
- 📁 **SD card as a USB drive**: copy ROMs and saves without pulling the card.
- 🔁 **Safe updates over USB**: `emulink ota` or the web console. The
  emulator writes the new firmware into its second slot while it runs,
  shows the progress on the screen and restarts into it; one that does not
  start rolls back to the firmware it came from. The web console's **Full
  flash** also writes the bootloader and partition table from the browser,
  Android included.
- 🩹 **Restarts itself when stuck**: when a CPU locks up, or a start or restart
  stands still, the Tab5 starts again by itself instead of staying dead.
- 🧩 **Game cores on the SD card**: each emulator's code loads from the card
  when its game starts, so the firmware is about 2.5 MB, and a core can be
  updated without it ([Core files](#core-files-on-the-sd-card)).

## What it plays

| System | Core | Status |
|---|---|---|
| Metal Gear Solid (PlayStation) | [mgs_reversing](https://github.com/FoxdieTeam/mgs_reversing) + [psyz](https://github.com/Xeeynamo/psyz), native ² | ~28 fps against the game's 30 fps cap |
| Star Wars Episode I: The Phantom Menace (PlayStation) | [tpm-decomp](https://github.com/esp-cpp/tpm-decomp) + psyz, native; Sony's library code is translated from your disc when it starts ² | 28–30 fps against the game's 30, measured in all 11 levels; movies at their full 15 fps |
| Star Wars: Jedi Knight – Dark Forces II (PC) | [OpenJKDF2](https://github.com/shinyquagsire23/OpenJKDF2), native ² | playable with sound, music and cutscenes |
| Star Wars: Jedi Knight – Mysteries of the Sith (PC) | OpenJKDF2 (its MotS mode), native ² | every level loads and plays, with sound, music and cutscenes |
| Quake (PC) | [quakegeneric](https://github.com/esp-cpp/quakegeneric) (WinQuake, software rendered), native ² | ~20 fps at 512x288 (10–18 in the biggest maps); the 1996 or 2021 release's data, the mission packs and Dimension of the Past; the CD's music; touch sticks, gamepad, keyboard and mouse |
| PC: Windows 95, Microsoft Golf 3.0 | [tiny386](https://github.com/esp-cpp/tiny386) (a 586 with its FPU, SB16, VGA), with an x86 → RISC-V recompiler ² | Windows 95 boots to its desktop in 30 s. Golf can be played: the first hole is there about 43 s after Quick Start, and a shot takes 15 to 20 s until its result, and 7 more until the next. The swing begins 1.3 s after the button |
| PC: SimCity 2000 Special Edition (DOS, Windows 95), Treasure Cove! (DOS) | tiny386, as above ² | The DOS version's menu is there after 33 s, the Windows version's (with `[start]`) after about 56 s with a tap on its intro film, 105 s without. Both can be played: about 11 frames a second while the pointer moves; a big city's map scrolls by a step in 0.5 to 1.2 s, the closer the faster. Treasure Cove! is at its title in under 9 s |
| Super Nintendo | snes9x2005 ² | full speed (SuperFX games: ~30 fps) |
| Game Boy Advance | gpSP ² | close to full speed; heavy scenes drop a few frames |
| Genesis / Mega Drive | gwenesis ¹ ² | full speed |
| Sega 32X | [PicoDrive](https://github.com/notaz/picodrive) ² (its SH-2 recompiler) | ~40 fps (Star Wars Arcade); a run-ahead toggle per game |
| NES | nofrendo ¹ ² | full speed (~3 ms a frame) |
| Game Boy / Color | gnuboy ¹ ² | full speed |
| Master System / Game Gear | SMS Plus ¹ ² | full speed |
| MSX | fMSX ¹ ² | runs (Metal Gear) |
| PICO-8 | femto8 ¹ ² | `.p8` and `.p8.png` carts |
| Doom | PrBoom ¹ ² | ~35 fps (shareware demo) |
| Dark Forces | The Force Engine ¹ ² | ~50 fps in the first level |
| Star Trek: 25th Anniversary | [ScummVM](https://github.com/esp-cpp/scummvm) (startrek engine) ² | intro, bridge, briefings, saves |
| Myst (the original, Windows CD) | ScummVM (mohawk engine) ² | intro and movies, point and click by touch |
| Monkey Island 1 and 2, Indiana Jones and the Fate of Atlantis (DOS, with speech) | ScummVM (scumm engine, v5) ² | 10 to 15 fps, the pace the games ask for; point and click by touch or pad, save states |
| Star Wars: Rebel Assault (DOS CD) | ScummVM (scumm engine, v7) ² | ~15 fps with sound; the pad steers and fires |
| Star Wars: Rebel Assault II (DOS CDs) | ScummVM (scumm engine, v7) ² | 640x400 at ~14 fps with sound; the pilot's name typed with the pad |

¹ Shared with [esp-box-emu](https://github.com/esp-cpp/esp-box-emu): each
core is a submodule holding the core plus its `port/` glue, written against
`BoxEmu`, which the Tab5 aliases to `Tab5Emu`.

² An [emulator SDK](https://github.com/esp-cpp/emu-sdk) core: one file
(`nes.core`, `genesis.core`, `gb.core` / `gbc.core`, `sms.core` / `gg.core`, `msx.core`, `doom.core`, `pico8.core`, `darkforces.core`, `gba.core`, `snes.core`, `32x.core`, `scummvm.core`, `mgs.core`, `tpm.core`, `jk.core`, `quake.core`, `pc.core`), built apart from the firmware against a versioned API, which runs
on any firmware build with that API's version (see
[Core files on the SD card](#core-files-on-the-sd-card)).

## Native ports

Some of the carts are not emulators. They are native ports of PC and
PlayStation games: the games' own code, as C, on the two 360 MHz RISC-V cores,
with a software rasterizer. The three below come from decompiled source. Quake,
Doom and Dark Forces are ports of this kind too, from released or rebuilt engine
source.

### Metal Gear Solid, natively

https://github.com/user-attachments/assets/24d01f38-ea30-4a68-a6e2-731dbd7e1fb0

<p>
<img src="docs/images/mgs-title.jpg" alt="Metal Gear Solid's title screen on the Tab5" width="32%"> <img src="docs/images/mgs-guards.jpg" alt="A cutscene: a guard at the elevator" width="32%"> <img src="docs/images/mgs-dock.jpg" alt="Snake at the dock, with the radar" width="32%">
</p>

The FoxdieTeam decompilation of the PlayStation game
([mgs_reversing](https://github.com/FoxdieTeam/mgs_reversing)) compiled for
the ESP32-P4, with [psyz](https://github.com/Xeeynamo/psyz) standing in for
the PSY-Q SDK, the GPU, the GTE and the SPU. Both on `esp32p4` branches of
esp-cpp forks. It boots the retail chain from the extracted US disc on the
card: the title, the opening, the dock, the elevator, topside; cutscenes
with the frame-buffer effects, codec calls, sound effects, music and
speech. Gameplay runs at about 28 fps against the game's own 30 fps cap. Both
cores draw, from front to back, so that nothing is drawn that something nearer
covers. Save states from the pause menu, the game's own memory card, and both
discs work. See [components/mgs/README.md](components/mgs/README.md), and
[docs/PLAYSTATION.md](docs/PLAYSTATION.md) for how it works.

### Star Wars Episode I: The Phantom Menace, decompiled

https://github.com/user-attachments/assets/a1001e13-553d-4048-aa23-dba5409316e3

<p>
<img src="docs/images/tpm-room.jpg" alt="The conference room, where the first level begins" width="32%"> <img src="docs/images/tpm-corridor.jpg" alt="Obi-Wan in the first level" width="32%"> <img src="docs/images/tpm-lightsaber.jpg" alt="The lightsaber in the corridor" width="32%">
</p>

The 1999 PlayStation game, USA Rev 1, through
[tpm-decomp](https://github.com/esp-cpp/tpm-decomp). All 869 functions of the
game are C now, each checked against the original. What is left,
Sony's library functions and the start code, is translated from your disc image
to RISC-V when the game starts, in about a second. The runtime around it is the
PlayStation (BIOS, interrupts, DMA, CD-ROM, MDEC, GPU ports), on the same psyz
rasterizer, GTE and SPU as the Metal Gear Solid port.

It goes through the title, the full-motion movies (MDEC video with XA audio at
the movies' full 15 fps) and the levels, at 28 to 30 fps with sound effects,
music and speech. Save states from the pause menu and the game's own memory card
work.

All you need is **your own disc image**. Nothing read from the disc is in
`tpm.core`, so the one CI builds is complete.

The next goal is a matching decompilation: C that compiles back to the
byte-identical executable, as mgs_reversing is for Metal Gear Solid. Today's C
does the same as the original, but not yet with the same instructions.
Contributions are very welcome. See
[components/tpm/README.md](components/tpm/README.md), and
[docs/PLAYSTATION.md](docs/PLAYSTATION.md) for how it works.

### Star Wars: Jedi Knight – Dark Forces II

https://github.com/user-attachments/assets/2e6b5173-f53a-4591-8347-96aa53e222f2

<p>
<img src="docs/images/jk-corridor.jpg" alt="A corridor in the second level" width="32%"> <img src="docs/images/jk-lightsaber.jpg" alt="The lightsaber, in the level it is named after" width="32%"> <img src="docs/images/jk-catwalk.jpg" alt="A walkway, with energy cells picked up" width="32%">
</p>

The 1997 PC game through [OpenJKDF2](https://github.com/shinyquagsire23/OpenJKDF2)
(our fork: [esp-cpp/OpenJKDF2](https://github.com/esp-cpp/OpenJKDF2),
branch `esp32p4`): the engine's software rasterizer draws the world at a
low internal resolution and the P4's 2D accelerator scales it to the panel,
with the HUD composited at full resolution. Playable on hardware with
sound, music, the full-motion cutscenes (Smacker video and audio at the
movies' full 15 fps; Start skips), saves, and a USB keyboard and mouse or a
gamepad. The port plan and its history are in [docs/PLAN.md](docs/PLAN.md).

Its 1998 expansion, Mysteries of the Sith, runs on the same port: a
metadata entry that points at a `jkmots.cd` marker starts the engine in
OpenJKDF2's MotS mode (`-motsCompat`), with the expansion's SMUSH (`.SAN`)
cutscenes. Install it in its own directory (below), not in Jedi Knight's.

## Gallery

Captured on the Tab5 over the USB link (`emulink screenshot`), at the
games' own resolution, scaled up.

| | | |
|:---:|:---:|:---:|
| <img src="docs/images/snes-dkc.png" alt="Donkey Kong Country on the Super Nintendo core" width="100%"><br>**Super Nintendo**: Donkey Kong Country | <img src="docs/images/snes-smw.png" alt="Super Mario World's title screen" width="100%"><br>**Super Nintendo**: Super Mario World | <img src="docs/images/snes-chrono-trigger.png" alt="Chrono Trigger's opening" width="100%"><br>**Super Nintendo**: Chrono Trigger |
| <img src="docs/images/gba-minish-cap.png" alt="The Minish Cap's title screen on the Game Boy Advance core" width="100%"><br>**Game Boy Advance**: The Minish Cap | <img src="docs/images/gba-metroid-fusion.png" alt="Metroid Fusion's title screen" width="100%"><br>**Game Boy Advance**: Metroid Fusion | <img src="docs/images/genesis-sonic3.png" alt="Sonic 3's opening on the Genesis core" width="100%"><br>**Genesis**: Sonic the Hedgehog 3 |
| <img src="docs/images/nes-smb3.png" alt="Super Mario Bros. 3's world map on the NES core" width="100%"><br>**NES**: Super Mario Bros. 3 | <img src="docs/images/gbc-links-awakening.png" alt="Link's Awakening DX's opening on the Game Boy Color core" width="100%"><br>**Game Boy Color**: Link's Awakening DX | <img src="docs/images/gg-streets-of-rage-2.png" alt="Streets of Rage II's title screen on the Game Gear core" width="100%"><br>**Game Gear**: Streets of Rage II |
| <img src="docs/images/doom.png" alt="Doom's first level" width="100%"><br>**Doom** (PrBoom) | <img src="docs/images/pico8-celeste.png" alt="Celeste's title screen on the PICO-8 core" width="100%"><br>**PICO-8**: Celeste | |

On the hardware (filmed: the picture is the running screen, set into a brighter
exposure of the case):

| | | |
|:---:|:---:|:---:|
| <img src="docs/images/hw-snes-smw.jpg" alt="Super Mario World on the Tab5" width="100%"><br>**Super Nintendo**: Super Mario World | <img src="docs/images/hw-genesis-sonic2.jpg" alt="Sonic the Hedgehog 2 on the Tab5" width="100%"><br>**Genesis**: Sonic the Hedgehog 2 | <img src="docs/images/hw-gba-minish-cap.jpg" alt="The Minish Cap on the Tab5" width="100%"><br>**Game Boy Advance**: The Minish Cap |
| <img src="docs/images/hw-32x-star-wars.jpg" alt="Star Wars Arcade on the Tab5" width="100%"><br>**Sega 32X**: Star Wars Arcade | <img src="docs/images/hw-doom.jpg" alt="Doom on the Tab5" width="100%"><br>**Doom** (PrBoom) | <img src="docs/images/hw-scummvm-monkey.jpg" alt="The Secret of Monkey Island on the Tab5" width="100%"><br>**ScummVM**: The Secret of Monkey Island |

https://github.com/user-attachments/assets/641a64b0-b3af-429b-8582-a38fc9a5cdad

## The launcher

<p align="center">
  <img src="docs/images/launcher.jpg" alt="The launcher on the Tab5: console tabs along the top, the games in a list with their save counts, on the Game Boy's green background; Batman: The Animated Series is selected, with its boxart, its name and a Play button" width="49%">
  <img src="docs/images/launcher-picker.jpg" alt="The console picker: a tile per console in its colors with its game count, over the dimmed launcher" width="49%">
  <img src="docs/images/launcher-settings.jpg" alt="The settings panel slid in from the right: volume, mute, brightness, video scaling, resume last save and USB drive" width="49%">
  <img src="docs/images/pause-menu.jpg" alt="The pause menu in a game: resume, save, load, slot, reset and quit, the settings, and the picture of the chosen save slot" width="49%">
</p>

- **Games by console**: the list is grouped by console, and each console
  has its own colors and background. The consoles are tabs along the top;
  left / right on the list jump to the previous / next console.
- **Save counts**: each game shows how many save states it has.
- **Console picker**: tap a console tab (or X on a gamepad, F on a keyboard)
  for a grid of the consoles, to show only one console's games or all of
  them again; left / right then move the filter to the next console.
  `emulink filter <console>` does the same over USB.
- **Boxart and names** come from `metadata.csv` on the card (see
  [SD card layout](#sd-card-layout)). Per-console art can go in
  `boxart/consoles/<key>.jpg`.
- **Settings** (B, or the gear) slide in from the right: volume, mute,
  brightness, the SD card as a USB drive, video scaling (original, fit,
  fill) and resume last save.
- **Pause menu** in game (BOOT button, the top-right corner, select+start on
  a gamepad): resume, save and load slots with screenshots, reset, quit,
  the same settings, and those of the game's core.

## Saves

- **Save states**: six slots a game in the pause menu, each with its picture.
  They are on the SD card, so they are still there after a restart. With
  **Resume last save** on, a game starts from the state you last saved or
  loaded.
- **Memory cards**: Metal Gear Solid (Mei Ling's codec frequency, 140.96) and The
  Phantom Menace (its own pause menu) save as on the PlayStation, to
  `saves/mgs_card1.mcd` and `saves/tpm_card1.mcd`. PC emulators read these files
  too.

What an update does to them:

| | After an update of the game's core |
|---|---|
| Memory cards | always load |
| Save states of the emulators, Jedi Knight, Quake, Doom, Dark Forces and ScummVM | are meant to load |
| Save states of Metal Gear Solid and The Phantom Menace | load **only if the game's core is the same as before**: before you update, save in the game too |

The states of these two hold the running game as it lies in memory. They stay
usable as long as an update leaves the game's own core as it was, whoever built
it; a firmware update alone usually does, but may not. One from another version
is refused before it changes anything, and the pause menu says why.

The PC has no slots, but is kept as it is whenever you quit it
([below](#a-pc-goes-on-where-it-was)).

A state that is damaged, or that was cut off because the power went while it was
saved, is noticed before the game gets it: its size and checksum are kept with the
slot's picture (`.sav.bin`). The pause menu says so, and **Load** once more tries it
anyway, for a file you have put there yourself. States from before 2026-12-28 have
no checksum until you save again.

## Web console

Plug the Tab5 into a computer and it brings its own control panel. Chrome or
Edge pops up a notification for
**[esp-cpp.github.io/tab5-emu](https://esp-cpp.github.io/tab5-emu/)**, the
firmware's WebUSB landing page: click it, pick the Tab5, and the page talks
to the device straight from the browser. There's nothing to install and no
server in between.

<p>
<img src="docs/images/web-console-screen.jpg" alt="Web console Screen tab: a capture of Donkey Kong Country next to an on-screen controller and save-state buttons" width="49%"> <img src="docs/images/web-console-library.jpg" alt="Web console Library tab: Super Nintendo games with boxart, console filters and Play / Remove buttons" width="49%">
</p>

- 📊 **Dashboard**: what's running (with its boxart), live frame-rate and
  memory graphs, the firmware and partition, the last reset reason, and a
  button that hands the SD card to the PC as a USB drive.
- 🖥️ **Screen**: capture the game's or the launcher's screen (or keep it
  **Live**), save it as a PNG, play with the on-screen controller or the
  keyboard (arrows, Z / X / A / S, Q / W for L / R, Enter = Start), save and
  load states, quit.
- 📚 **Library**: the games by console with their boxart and counts. Search,
  filter (the launcher too, if you like), **Play** any of them, or **Add a
  game**: choose the ROM and its cover and the page uploads both and adds the
  `metadata.csv` line. **Remove** undoes it.
- 📁 **Files**: browse the SD card, download, upload by drag and drop, new
  folder, delete.
- ⚙️ **Settings**: volume, mute, brightness, video scaling and resume last
  save, shown in the launcher at once and saved to the card a moment later.
- 🔧 **System**: chip, memory, ESP-IDF, OTA state and the services on the
  link; restart (or into download mode), and **Update firmware**, which
  sends the newest published build to the running emulator and copies its
  game cores to the SD card: one click, about a minute, no file to pick.
  **My own build** takes your `build/tab5-emu.bin`. **Core files** checks that
  the running firmware's game core files are on the SD card, and copies them
  from the published build or from a build's `cores` folder (the Dashboard
  says when some are missing).
- 🧰 **Full flash**: writes a whole build through the ROM download mode
  (esptool-js): bootloader, partition table, OTA data and the emulator. The
  images are the newest published build (a release, or a later build of main),
  which the Pages workflow puts next to the page, or your own build's files. The
  page restarts the Tab5 into download mode, then you pick its port.
  - A Tab5 that no longer starts can be flashed too, without a connection.
  - On Android the port is opened over WebUSB, since Android's Web Serial
    does not list it.
  - NVS is left alone, and so is the SD card, except that the published
    build's game core files are copied to it once the Tab5 is back.
- 📜 **Console**: the log over Web Serial (pick the console's port),
  filtered, followed, saved to a file.

<p>
<img src="docs/images/web-console-dashboard.jpg" alt="Web console Dashboard: Donkey Kong Country running, with performance, memory, device and SD card panels" width="32%"> <img src="docs/images/web-console-settings.jpg" alt="Web console Settings tab: volume, mute, brightness, video scaling and resume last save" width="32%"> <img src="docs/images/web-console-system.jpg" alt="Web console System tab: ESP32-P4 details, firmware update and restart" width="32%">
</p>

**How it works:** the composite USB device has a vendor (WebUSB) interface
that carries the same link as `tools/emulink`, and its descriptor names the
landing page, which is how the browser knows where to go. The page is plain
HTML, CSS and ES modules in
[emulink's `web/`](https://github.com/esp-cpp/emulink/tree/main/web) (shared with
esp-box-emu, no build step), published to GitHub Pages from `main`. One program
owns the
link at a time, so close `emulink` before opening the page and the other way
round. To work on the page, `python3 -m http.server -d web 8000` and open
http://localhost:8000 (WebUSB needs https or localhost);
[its README](https://github.com/esp-cpp/emulink/blob/main/web/README.md) has
the details.

## Hardware

No hardware to build: the [M5Stack Tab5](https://docs.m5stack.com/en/core/Tab5)
runs the firmware as it comes.

| | |
|---|---|
| SoC | ESP32-P4 (dual RISC-V @ 360 MHz, FPU, PPA 2D accelerator, 32 MB PSRAM) |
| Display | 5" 1280x720 MIPI-DSI (portrait-native, rotated to landscape) |
| Touch | GT911 capacitive |
| Audio | ES8388 codec + NS4150B amp, dual mics |
| Storage | microSD (SDMMC 4-bit) |
| Input | touch (virtual gamepad), BOOT button (pause menu), USB keyboard / mouse / gamepad on the USB-A port (hubs supported), Switch Pro and wired Xbox controllers |
| USB-C | serial console, the USB link (web console, `emulink`), and the SD card as a USB drive |

## Get started

1. Put the firmware on the Tab5, with the SD card in it. One of:
   - **From the browser** (Chrome or Edge, on a desktop or Android): the
     [web console](https://esp-cpp.github.io/tab5-emu/)'s **Full flash** tab.
     It copies the game cores to the SD card too.
   - **With the programmer** for Windows, macOS or Linux from the
     [latest release](https://github.com/esp-cpp/tab5-emu/releases/latest): run
     it with the Tab5 plugged in. Then connect the web console once, which
     copies the game cores ([Core files](#core-files-on-the-sd-card)), or copy
     `cores/` from the release's `firmware-binaries.zip` to the card.
   - **From source** ([Build](#build)).

   A Tab5 without this firmware yet goes into download mode when you hold its
   BOOT button while resetting it. Later updates are one click: **Update
   firmware** on the web console's System tab, or `emulink ota`.
2. Put your games, their boxart and a `metadata.csv` on a microSD card
   ([SD card layout](#sd-card-layout)). The web console's **Library** tab can
   add games one at a time over USB.
3. Insert the card, power on and pick a game.

### SD card layout

```
/sdcard/
  metadata.csv                # rom_path, boxart_path, name
  cores.csv                   # optional: file types of cores the firmware does not
                              # know (see below)
  cores/*.core                # the game cores (copied by emulink ota / cores
                              # or the web console)
  boxart/*.jpg                # baseline JPEG, ~400x400
  boxart/consoles/<key>.jpg   # optional per-console art for the launcher
  jk/                         # your Jedi Knight install (copy from CD / GOG)
    jk.cd                     # (any marker file; metadata points here)
    episode/JK1.gob JK1CTF.gob JK1MP.gob
    resource/Res1hi.gob Res2.gob jk_.cd
    resource/video/*.SMK      # optional, cutscenes
    MUSIC/Track12.wav ...     # optional, the soundtrack: run
                              # tools/convert_music.py <game dir> on the GOG / Steam
                              # MUSIC folder (IMA ADPCM; the .ogg originals also
                              # play, but Vorbis decoding costs ~75% of a core)
    player/                   # saves / settings (created)
  jkmots/                     # Mysteries of the Sith, copied from its CD's GAMEDATA/
    jkmots.cd                 # (marker file: the engine runs in its MotS mode)
    episode/JKM.goo JKM_KFY.goo JKM_MP.goo JKM_SABER.goo
    resource/JKMRES.goo JK_.CD
    resource/JKMSNDLO.goo     # from the CD's GAMEDATA/MININSTALL/
    resource/video/*.SAN      # optional, cutscenes
    MUSIC/1/Track2.ogg ...    # optional, the CD's audio tracks 2-14; then
                              # tools/convert_music.py jkmots makes the .wav
    player/                   # saves / settings (created)
  mgs/                        # Metal Gear Solid, extracted from your own US disc
    STAGE.DIR RADIO.DAT FACE.DAT ZMOVIE.STR VOX.DAT DEMO.DAT BRF.DAT
                              # (components/mgs/mgs_reversing/port/extract_disc.py)
    TEXT.DAT                  # optional, the menus' English text (same script)
    DISC2/                    # optional, the second disc's files
  tpm/                        # The Phantom Menace, USA Rev 1: the .bin of a bin/cue rip
    Star Wars - Episode I - The Phantom Menace (USA) (Rev 1).bin
  startrek/                   # Star Trek: 25th Anniversary data, plus a marker
    startrek.scummvm          # file *.scummvm (ScummVM detects the game)
  myst/                       # Myst, from its Windows CD: the *.DAT files and qtw/,
    myst.scummvm              # plus a marker
  rebel1/                     # Rebel Assault: its CD's files, plus a marker
    rebel1.scummvm
  rebel2/                     # Rebel Assault II: both CDs' files in one folder,
    rebel2.scummvm            # plus a marker
  monkey1/ monkey2/ atlantis/ # Monkey Island 1 and 2, Fate of Atlantis: the .000 and
    monkey2.scummvm           # .001 files, the speech as .SOU (the core has no Ogg
                              # Vorbis: not .sog), plus a marker
  doom/                       # doom1.wad, doom.wad, doom2.wad, ... (the IWADs)
  darkforces/                 # your Dark Forces install: DARK.GOB, SOUNDS.GOB, TEXTURES.GOB, SPRITES.GOB, LFDs
  quake/                      # Quake: the folder holding id1/
    id1/                      # pak0.pak pak1.pak (the shareware: pak0.pak alone; the
      id1.quake               # 2021 release: its pak0.pak), plus a marker file *.quake
      localization/           # loc_english.txt, from the 2021 release's QuakeEX.kpf
      music/track02.ogg ...   # optional, the CD's music (the 2021 release has it); then
                              # tools/convert_music.py quake/id1 --rate 22050 makes
                              # the .wav (IMA ADPCM, ~3% of a core; the .ogg ~80%)
    hipnotic/ rogue/ dopa/    # a mission pack (or a mod's folder): its paks and a marker,
                              # hipnotic.quake; its own music/ (convert it as id1's),
                              # else id1's
  pc/win95/                   # a PC (any folder): its settings file, *.pc (below)
    win95.pc                  # and what it names, beside it:
    bios.bin vgabios.bin      # SeaBIOS's, from tiny386's release (tiny386.tar.xz)
    win95.img                 # the hard disk: your own Windows 95 installed on it
    ms_golf_3.iso             # a CD image (optional)
    win95.pc.kept0 .kept1     # the PC as it was when you quit it (created)
    win95.img.old             # what its disk had before (created: up to 192 MB)
  nes/ snes/ gbc/ gba/ sms/ gg/ genesis/ 32x/ msx/ pico8/
                              # cartridge ROMs (any folder: metadata.csv has the paths)
  saves/                      # save states and their screenshots; the PlayStation
                              # games' memory cards (tpm_card1.mcd, mgs_card1.mcd:
                              # raw 128 KB images, as PC emulators use)
  settings.bin core_settings/ # the launcher's and the cores' settings (created)
```

`metadata.csv` has one line per game: rom path, boxart, name. The platform
comes from the path: `.nes` NES, `.sfc`/`.smc` SNES, `.gb`/`.gbc` Game Boy /
Color, `.gba` Game Boy Advance, `.sms` Master System, `.gg` Game Gear,
`.md`/`.gen` Genesis (or 32X, if the ROM says so), `.32x` Sega 32X, `.rom` MSX,
`.p8`/`.p8.png` PICO-8, `.wad` Doom,
`DARK.GOB` Dark Forces, `*.scummvm` ScummVM, `*.quake` Quake, `*.pc` PC, `jk.cd` Jedi Knight,
`jkmots.cd` Mysteries of the Sith, `STAGE.DIR` Metal Gear Solid,
`SLUS_008.84` The Phantom Menace.

```csv
jk/jk.cd, boxart/jk.jpg, Star Wars: Jedi Knight - Dark Forces II
jkmots/jkmots.cd, boxart/jkmots.jpg, Star Wars: Jedi Knight - Mysteries of the Sith
mgs/STAGE.DIR, boxart/mgs.jpg, Metal Gear Solid
tpm/SLUS_008.84, boxart/tpm.jpg, Star Wars Episode I: The Phantom Menace
myst/myst.scummvm, boxart/myst.jpg, Myst
startrek/startrek.scummvm, boxart/startrek.jpg, Star Trek: 25th Anniversary
rebel1/rebel1.scummvm, boxart/rebel1.jpg, Star Wars: Rebel Assault
rebel2/rebel2.scummvm, boxart/rebel2.jpg, Star Wars: Rebel Assault II
quake/id1/id1.quake, boxart/quake.jpg, Quake
pc/win95/win95.pc, boxart/msgolf3.jpg, Windows 95 (Microsoft Golf 3.0)
pc/sc2000/sc2000.pc, boxart/simcity2000.jpg, SimCity 2000 (DOS)
genesis/sonic.md, boxart/sonic.jpg, Sonic the Hedgehog
snes/smw.sfc, boxart/smw.jpg, Super Mario World
gba/mk.gba, boxart/mk.jpg, Mario Kart: Super Circuit
```

No game data is included. A real `gba_bios.bin` next to a GBA ROM is used
when present; otherwise the open-source BIOS built into gpSP is used.

A PC is a `*.pc` file, [tiny386's](https://github.com/hchunhui/tiny386)
ini, whose paths are from its own folder:

```ini
[pc]
bios = bios.bin
vga_bios = vgabios.bin
mem_size = 12M         ; (the default: what the core's 18 MB leaves room for
vga_mem_size = 1M      ;  with the recompiler's code and blocks)
hda = win95.img        ; hda-hdd: hard disks; cda-cdd: CD images (cdb: the
cdb = ms_golf_3.iso    ;  primary slave, as a Windows 95 install has it)
fill_cmos = 1
[display]
width = 800            ; the screen the VGA draws in (640x480 and 800x600
height = 600           ;  modes fit), up to 1024x768
[cpu]
gen = 5                ; a 586
fpu = 1
[start]                ; (optional) a program in place of Windows' desktop, without quotes
program = C:\Program Files\Microsoft Games\Golf 3.0\MSGOLF.EXE
```

The disk image is plain sectors, 16 heads and 63 sectors a track (504 MB
at most without the BIOS's translation). Windows 95 installs best in QEMU
with tiny386's devices (`-M pc,acpi=off -cpu pentium`, `-device sb16`,
1 MB of VGA memory), from its CAB files copied to the disk;
[patcher9x](https://github.com/JHRobotics/patcher9x) fixes its "protection
error" on fast CPUs and [VMDisp9x](https://github.com/JHRobotics/vmdisp9x)'s
VESA driver gives 256 colours (the "VESA ISA Adapter").

The pause menu's **Picture while busy** says how many frames a second are shown
while the PC works: 10, 15 or 30. Fewer leave it more speed (15 instead of 30:
about 2 %; 10: another 4). While it waits for you there are always up to 30.

With a `[start]` program, Windows 95 starts straight into it, without Explorer:
Golf's menu is there 42 s after the launch instead of some 80, and with more of
the PC's time and memory for the game. When the program ends, Windows is shut
down and the launcher comes back. (With a wallpaper or a black desktop the core
can't tell: end the game from the pause menu then.) For this the core changes
one line on the disk image before the PC starts, `shell=` in
`C:\WINDOWS\SYSTEM.INI`, and keeps the line there was beside it. It puts that
back when the pause menu's **Start its program** is off, or the `.pc` file names
none (from the next launch on, not at the pause menu's reset). So two `.pc`
files with the same image can be two entries in the launcher, one for the game
and one for the desktop. The disk must be `hda`, its first partition FAT16.

A disk with only DOS on it starts in a few seconds, and the game from its
`AUTOEXEC.BAT`. For games with a mouse, load a DOS mouse driver
([CuteMouse](https://cutemouse.sourceforge.net) works): the touch screen and the
pad move its pointer. The sound card is a Sound Blaster 16
(`SET BLASTER=A220 I5 D1 H5 T6`). A CD needs a driver for an ATAPI drive and
`MSCDEX`. If the last line of `AUTOEXEC.BAT` switches the PC off (APM, INT 15h
function 5307h), the launcher comes back when the game ends. What has to be typed
needs a USB keyboard.

### A PC goes on where it was

Quit a PC from the pause menu, in the middle of a game if you like: it is kept as
it is (3 seconds), and the next time it goes on there, 3 seconds after Play instead
of the 44 of a start with Golf. End it in Windows itself, and the next start is one
from the beginning.

A running Windows and its disk belong together, so the disk has a way back:

- **The disk image is always the newest one.** (Before you copy it, shut Windows
  down: one that is only kept has some of its writes still in its memory.)
- What a piece of it had before goes into `<image>.old`. If the PC kept last turns
  out to be damaged, the one kept before it goes on, with the disk as it was then.
  What was saved in between is lost in that case.
- Changed the image on a computer? Then the kept PC doesn't fit it any more, and is
  left alone: a start from the beginning.

The pause menu has three settings for it:

| | |
|---|---|
| **Continue where it was** | off: every start is one from the beginning |
| **After a sudden end** (the battery was empty, say) | "Keep the disk": Windows starts from the beginning, with all that was written. "Go back": the PC goes on where you quit it last, with its disk as it was then |
| **Back to last shutdown** | on: the next start is one from the beginning, with the disk as it was when Windows was shut down last (or when the PC was first started here, if it never was). What was saved since is lost, also by another `.pc` file with the same disk. It does that once. For another time, switch it off, start the PC, and switch it on again |

The way back to the last shutdown ends when more than 96 MB of the disk were
written since. PCs with a floppy image aren't kept.

You can delete the `.kept` files at any time, and `.old` too, unless the PC doesn't
start and says that its disk was being put back: then only `.old` has the rest. When
you put a backup of the image in its place, delete its `.old` as well. PCs with two
hard disks go back with both, or not at all. If Windows
can't switch the PC off itself and stays at "It's now safe to turn off your
computer", choose the pause menu's **Reset** there, not **Quit**: that screen would
be kept. The core doesn't notice such a shutdown either: "Back to last shutdown"
leads to an earlier one then, or to the first start here.

### cores.csv: which core plays which file

The firmware knows its own cores' file types
([components/rom_info/cores.csv](./components/rom_info/cores.csv)). For any other core, put a
`cores.csv` of your own on the card, next to `metadata.csv`. With it, a new core needs no new
firmware, only:

1. its core file, `cores/<core>.core` (`emulink cores <core>.core` copies it),
2. a line in `cores.csv`,
3. the games, in `metadata.csv` as always.

```csv
[consoles]
# key, name, short name (only for a console the firmware does not know)
ngp, Neo Geo Pocket, NGP

[files]
# file, core, console, options
.ngp, ngp, ngp, load
```

- **file:** the end of the file name if it starts with a dot (`.ngp`), else all of it
  (`stage.dir`). Upper and lower case are the same.
- **core:** `<core>.core` in the card's folder `cores`.
- **console:** where the game list shows it: a key from the firmware's `cores.csv` or your own. Its
  art is `boxart/consoles/<key>.jpg`.
- **load:** the firmware reads the file into memory for the core. Leave it out for a core that reads
  its files itself.

Your lines come before the firmware's, so you can also give a file type to another core. A game is
listed only if its core ships with the firmware or is on the card. What is wrong with a line is in the
log (`emulink log`, at the start).

### Build

Requires ESP-IDF v6.1 or later.

```sh
git clone https://github.com/esp-cpp/tab5-emu
cd tab5-emu
git submodule update --init components/emulink components/emu-ui components/emu-sdk \
    components/jk/OpenJKDF2 components/mgs/mgs_reversing components/mgs/psyz \
    components/tpm/tpm-decomp components/genesis/gwenesis components/pico8/femto8 \
    components/nes/nofrendo components/gbc/gnuboy components/msx/fmsx \
    components/sms/smsplus components/doom/prboom components/darkforces/TheForceEngine \
    components/picodrive/picodrive components/quake/quakegeneric components/pc/tiny386
git -C components/picodrive/picodrive submodule update --init pico/sound/emu2413
git submodule update --init --depth 1 components/scummvm/scummvm
idf.py set-target esp32p4
idf.py build flash monitor
# the build's game core files, to the SD card (see below)
(cd tools/emulink && python -m emulink cores ../../build)
```

`idf.py flash` writes only the flash: the game cores' code is in
`build/cores/`, and the firmware loads it from the SD card. `emulink cores`
copies it there over USB (`emulink ota` does it as part of an update); so
does the web console's System tab. See
[Core files](#core-files-on-the-sd-card).

The flash runs at 120 MHz, which needs this project's bootloader: over-USB
updates only replace the app, so a board whose bootloader came from an older
build (80 MHz) is flashed once with `idf.py flash`, or with the web console's
**Full flash**. Without a BOOT button press, `emulink reboot --bootloader`
puts the Tab5 in its download mode for `idf.py flash`; the Full flash does
that itself.

Don't use `--recursive`: the engines' own submodules are desktop-only
dependencies (this is the list CI checks out).

**After pulling a newer version**, update the submodules and delete two files that
ESP-IDF made for the old one, before you build:

```sh
git pull && git submodule update
rm -f sdkconfig dependencies.lock    # made anew: the settings, the components' versions
```

ESP-IDF keeps them if they are there. With the old `dependencies.lock`, some of espp's
parts would stay old. With the old `sdkconfig`, changed defaults would not reach your
build. Memory is the first to suffer, and with it the save states of Metal Gear Solid
and The Phantom Menace, which need everything at its usual address.

### Updates over USB

The flash has two emulator slots of the same size (`ota_0` and `ota_1`,
7.875 MB each, [partitions.csv](partitions.csv); the emulator is ~2.5 MB).
`emulink ota build/tab5-emu.bin` and the web console's **Update firmware**
send the new firmware to the emulator itself (the espp OTA service, module
0 of the USB link): it writes the slot it is not running from, checks the
image and restarts into it. The screen shows the progress meanwhile (keep
the cable in); the launcher takes no game until it is done. A game must be
quit first: the emulator does not write its flash while one runs. With
rollback on, a new firmware that resets before it is up (marked valid once
the launcher runs) falls back to the slot it was updated from.

<p align="center">
  <img src="docs/images/update.jpg" alt="The Tab5 while it is updated: Updating firmware, 43 %, a progress bar, and the note to keep the USB cable connected" width="60%">
</p>

It only takes a firmware that can do the same in turn (it says so in its
image: emulink's `EmulinkAppDesc`): one from before the in-app update, or
another app, would leave the Tab5 with no way to update over USB again, so
the emulator and `emulink ota` refuse it. A serial flash installs anything.

After updates over USB the Tab5 may be running `ota_1`. `idf.py flash` and
`idf.py app-flash` write the app to `ota_0` and the blank OTA data with it
(this project adds it to `app-flash`), so the app they write is the one that
boots. Writing `tab5-emu.bin` to 0x20000 by other means (esptool by hand)
does not do that: write `ota_data_initial.bin` to 0x10000 with it, or the
Tab5 keeps booting the other slot.

**Moving a Tab5 from the older layout.** Up to this layout the flash had
one 14 MB emulator slot and a small updater app (`updater/`) in `ota_1`,
which updates rebooted into. A partition table only changes with a serial
flash, so such a Tab5 is moved once with `idf.py flash` (BOOT held while
resetting it, or `emulink reboot --bootloader`), or with the web console's
**Full flash** of a build with this layout; the SD card is not touched.
Until then it keeps updating through its updater: the new firmware sees
that its `ota_1` is too small for an emulator, offers no OTA service, and
the hosts restart it into the updater as before (the screen says so).

## Controls

**Touch**: while no USB gamepad or keyboard is connected, each console's own
pad is drawn on the screen. It sits in the side bars when they are wide
enough, and over the picture otherwise (with the Fill video setting too).

- Left third: d-pad (relative to the pad's center).
- Right: the face buttons, named as on the console's pad: B / A on the NES
  and Game Boy, 1 / 2 on the Master System, A / B / C on the Genesis, the
  PlayStation shapes in Metal Gear Solid and The Phantom Menace. A finger
  can slide from one to the next.
- Above them: the shoulders and triggers, on consoles that have them.
- Bottom corners: SELECT / START, or the console's own (PAUSE, F1, Doom's
  MAP / MENU).
- The pause button in the top-right corner, or the BOOT button: pause menu.

**USB keyboard / mouse / gamepad** on the USB-A port, directly or through a
hub (the host runs at full speed, so hubs work). Devices are decoded from
their HID report descriptors (espp `hid-rp` report map), so any standard HID
gamepad works:

- Face buttons by position (A = east, B = south, X = north, Y = west).
- Shoulders and triggers = L / R; the triggers are also reported on their
  own as L2 / R2.
- Select / start, and the Consumer "back" / "menu" controls of mobile pads.
- D-pad, hat or left stick = d-pad.
- Select+start or the home button = pause menu.
- Known layouts: Xbox-style and DirectInput / DualShock numbering, Backbone
  Pro quirks.
- Keyboards: arrows, Z / X / A / S, Enter, Shift / Backspace, Q / W (L / R)
  and E / R (L2 / R2).

Two kinds of controller that a HID decoder cannot read work too, through
espp's `switch_pro` (`SwitchProHost`) and `xbox_host` (`XboxHost`):

- **Switch Pro controller** (and controllers that present themselves as one):
  its USB handshake runs when it is plugged in, the sticks use its own
  calibration, and its player lights show.
- **Wired Xbox controllers**: Xbox 360 and controllers in their X-input mode
  (8BitDo's, for example), and Xbox One / Series. Xbox 360-style pads show the
  player on their LED ring.

They use the same button positions as the HID gamepads; capture or home opens
the pause menu.

<details>
<summary><strong>Per-game controls</strong></summary>

**Jedi Knight** gets the full keyboard and mouse look. On a gamepad the left
stick strafes, the right stick looks, R = fire, L = secondary fire,
A = activate, B = jump, X = crouch, Y = use item. With touch only it has its
own layout: a move stick and a look stick (each starts where the thumb
lands), FIRE / ALT / JUMP / DUCK / ACT / ITEM, and weapon and Force power
buttons along the top. The pause menu's Move / Look sensitivity rows
(25-300 %) tune the sticks, saved per game.

**Dark Forces** shows the touch gamepad in a mission; in its menus touch is
the mouse.

**Metal Gear Solid** uses the PlayStation layout by position: face buttons as
Cross / Circle / Square / Triangle, L1 / R1 on the shoulders, L2 / R2 on the
triggers for the item and weapon menus, so a pad with triggers (or the
keyboard's E / R) is needed for those.

**Star Trek: 25th Anniversary** and **Myst**: touch is the mouse (two
fingers = right click), as are a USB mouse and the gamepad (A / B = left /
right click; start is Escape, which skips a movie).

**Rebel Assault I and II**: the gamepad is the game's joystick (the d-pad or
either stick aims and steers, A fires) and touch aims too (a USB mouse, when
one is plugged in, aims as a mouse). Where Rebel Assault II
asks for a pilot's name or a password, the pad picks letters: up / down
change the last one, right adds one, left deletes it, A is Enter.

**MSX**: A / B are the joystick's two fire buttons, start is the MSX's F1 key
(pause in Konami's games), select shows the on-screen keyboard and Y opens
fMSX's own menu.

**PC**: the touch screen is a trackpad (a finger moves the pointer, a tap
clicks, two fingers right click, a finger held still for 0.2 s holds the button:
to drag, or for a swing in Golf; a finger that only trembles moves nothing); the
gamepad's d-pad / stick moves the pointer too (A / B left / right click, X Enter,
Y Escape); a USB keyboard and mouse are the PC's.

New controllers: the console prints each device's decoded buttons on change
(debug level in `usb_hid.cpp`); a wrong mapping is a quirk-table entry in
espp's `hid-rp-report-map.hpp`.
</details>

## How it works

```mermaid
flowchart LR
    card["SD card:<br/>games and cores"]
    fw["Firmware:<br/>launcher, pause menu,<br/>hardware, USB link"]
    core["The game's core,<br/>loaded while it plays"]
    hw["Screen, sound,<br/>touch, USB pads"]
    pc["Web console,<br/>emulink"]
    card -- "one core file" --> core
    fw <-- "versioned API" --> core
    fw <--> hw
    pc <-- "USB-C" --> fw
```

No emulator is in the firmware. It loads the one core that a game needs from the
SD card, gives it the screen, sound, input and memory, and takes all of it back
when the game ends. The details, with diagrams:

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): the whole system. The start, the
  main loop, the two CPUs, how a frame gets to the screen, sound, input, memory,
  saves, and what happens after a hang.
- [docs/CORES.md](docs/CORES.md): the game cores. How they are loaded, what each
  does on which CPU, the recompilers, and how to add one.
- [docs/PLAYSTATION.md](docs/PLAYSTATION.md): how Metal Gear Solid and The Phantom
  Menace run without an emulator.
- [docs/USB-LINK.md](docs/USB-LINK.md): the USB link, firmware updates and the web
  console.

## Development

### Layout

```
main/               app_main, Cart base class, per-game carts
components/
  tab5-emu/         HAL (Tab5Emu): display / PPA video path, audio, SD, input, USB
  emu-ui/           the launcher and pause menu screens (shared with esp-box-emu)
  gui/              the launcher's Tab5 side: games, boxart, settings
  menu/             the in-game pause menu (resume/reset/save/load/quit) on emu-ui
  rom_info/         metadata.csv parsing, consoles
  statistics/       frame timing
  emulink/          the USB link (shared with esp-box-emu), with emulink and the web console
  emu-sdk/          the emulator SDK: what cores are built against, and their loader
  settings/         settings.bin: the launcher's settings, each game's last slot
  jk/               OpenJKDF2 port: engine submodule + ESP32 platform layer + glue
  mgs/              Metal Gear Solid: mgs_reversing (the game, its port and core) + psyz submodules
  tpm/              The Phantom Menace: tpm-decomp submodule (the game's C, translator, runtime) + glue
  scummvm/          ScummVM (startrek, mohawk's Myst, scumm's v7 games) with its ESP32 backend
  quake/            Quake: quakegeneric submodule (WinQuake) + the core's platform layer
  pc/               a PC: tiny386 submodule (with its recompiler) + the core's glue
  gba/ snes/ picodrive/
                    the Tab5-only emulator cores (picodrive: 32X) and their glue
  nes/ gbc/ sms/ msx/ genesis/ doom/ darkforces/ pico8/
                    the cores shared with esp-box-emu (submodules: core + port/ glue)
  pool_allocator/   the allocator MSX, Doom and Dark Forces run in their 4 MB block
  shared_memory/    the allocator the shared cores use for their working memory
tools/              build steps, music conversion; tools/emulink: a link into the submodule
web/                the web console: a link into the emulink submodule
updater/            the updater app of the older partition table (Tabs not moved yet; partitions-old.csv)
docs/               how it works (above), and PLAN.md: the early plan and history
```

### emulink

`tools/emulink` drives the Tab5 over the USB link from a script: `status`,
`roms`, `launch`, `press`, `tap`, `screenshot`, `save` / `load`, `ls` /
`push` / `pull`, `add-rom`, `settings`, `filter`, `drive on|off`, `ota`,
`cores`, `coredump`. It needs pyusb (in the ESP-IDF Python environment). The
screenshots in this README were taken with it.

### Core files on the SD card

Every game's core is an [emulator SDK](https://github.com/esp-cpp/emu-sdk)
core file, not part of the firmware's link: the cores (the `sdk/` folders of
[`components/nes/nofrendo`](https://github.com/esp-cpp/nofrendo),
[`components/genesis/gwenesis`](https://github.com/esp-cpp/gwenesis),
[`components/gbc/gnuboy`](https://github.com/esp-cpp/gnuboy),
[`components/sms/smsplus`](https://github.com/esp-cpp/smsplus),
[`components/msx/fmsx`](https://github.com/esp-cpp/fmsx),
[`components/doom/prboom`](https://github.com/esp-cpp/prboom),
[`components/pico8/femto8`](https://github.com/esp-cpp/femto8),
[`components/darkforces/TheForceEngine`](https://github.com/esp-cpp/TheForceEngine),
`components/gba`, `components/snes`, `components/picodrive`,
[`components/mgs/mgs_reversing`](https://github.com/esp-cpp/mgs_reversing),
[`components/tpm/tpm-decomp`](https://github.com/esp-cpp/tpm-decomp),
`components/scummvm`, `components/jk`, `components/quake` and `components/pc`) are built against the SDK (`components/emu-sdk`) into a
file per console or game: `nes.core`, `genesis.core`, `gb.core`, `gbc.core`,
`sms.core`, `gg.core`, `msx.core`, `doom.core`, `pico8.core`,
`darkforces.core`, `gba.core`, `snes.core`, `32x.core`, `scummvm.core`,
`mgs.core`, `tpm.core`, `jk.core`, `quake.core` and `pc.core`. They live on the SD card, not in the
firmware image, and call the firmware only through the SDK's versioned API:
they run on any firmware with that API's version, whatever else changed.

- **What the SDK gives them:** the GBA's RISC-V recompiler, the SuperFX's and
  the 32X's SH-2 one run their code from the SDK's code memory (The Phantom
  Menace's translator from its core's own); ScummVM's
  games keep what they allocate in an arena, MGS and TPM their PSX's RAM and
  VRAM and Jedi Knight its engine heap in the core's scratch block (the ROM
  arena); the PlayStation games' VRAM fills run on the PPA, and their memory
  cards are the firmware's files for them; Jedi Knight's touch sticks and
  buttons are the SDK's touch layouts, drawn by the firmware, and its HUD a
  layer the firmware draws over the 3D view.
- **Loading:** when a game starts, the firmware reads its core file into
  PSRAM (about 14 MB/s), checks it, links its imports and maps it at its own
  address ([`main/sdk_cart.hpp`](main/sdk_cart.hpp),
  [`main/sdk_host.cpp`](main/sdk_host.cpp)); a core's hot code and data go
  to internal RAM while there is room. The PSRAM for a core need not be in one
  piece. The firmware gives the memory back when the game ends. A file that is missing, damaged or for another SDK version is
  refused: the launcher says why, and `emulink launch` fails with the same
  message.
- **Settings:** a core's own settings appear in the pause menu, and their
  values are kept in `core_settings/<core>.txt` on the card (a game's own
  ones, such as the 32X's run-ahead, as `key@<ROM file>=value`).
- **On the card:** `/sdcard/cores/<core>.core`, kept across updates. The
  build makes them and lists them in `build/cores/cores.json` as
  `shared_files`; the copying below copies one only where the card's file
  differs, so an update whose cores did not change copies none of them, and
  `emulink cores <core>.core` installs a core file by itself. (`cores.json`
  still names a folder of the build's own, `cores/<the first 8 hex digits of
  the ELF SHA-256>`, from when the cores were a code overlay linked with the
  firmware: it holds nothing now.)
- **Getting them there:** `emulink ota build/tab5-emu.bin` copies the files
  before the update and deletes other builds' folders after it.
  `emulink cores <build folder>` does the same for the firmware already
  running (after `idf.py flash`). The web console's System tab, and its Full flash of the
  published build, do it from the browser. By hand: copy
  `build/cores/*.core` to `cores.shared_dir` (`/sdcard/cores`).

### USB drive (file transfer)

Settings > "USB drive" exposes the SD card as a USB mass storage device on
the USB-C port, so ROMs, boxart and game data can be copied without pulling
the card. The console and the USB link stay up meanwhile (all three are
functions of one composite USB device), but nothing on the Tab5 can use the
card, so the launcher cannot start games. Ejecting the drive on the PC does
not hand it back by itself: eject it there, then switch "USB drive" off to
get the card and the updated ROM list back. `emulink drive on` / `emulink
drive off` do the same from a script (drive off ejects it first on macOS).

### Hangs and crashes

A CPU that is locked up for five seconds, a restart that does not finish and a
start that stands still all end in a new start
([how](docs/ARCHITECTURE.md#when-something-hangs-or-crashes)). A game that only
goes round in circles does not: `emulink reboot` ends that.

Core dumps go to flash (`coredump` partition). The next start prints a short crash
report on the console, and `emulink coredump` fetches the last dump over USB:

```sh
python -m emulink coredump -o core.bin       # in tools/emulink
python -m esp_coredump --chip esp32p4 info_corefile -t raw -c core.bin build/tab5-emu.elf
```

A terminal which opens the console port with DTR low and RTS high resets
the chip (`rst:0x17 CHIP_USB_UART_RESET`); keep both asserted, or expect a
reboot whenever the console re-enumerates (after the USB drive).

## The esp-cpp handhelds

tab5-emu and [esp-box-emu](https://github.com/esp-cpp/esp-box-emu) are one
project on two devices. Both are built on [ESPP](https://github.com/esp-cpp/espp)
and share the emulator cores, the USB link, `emulink` and the web console.

| | **tab5-emu** | **[esp-box-emu](https://github.com/esp-cpp/esp-box-emu)** |
|---|---|---|
| Device | [M5Stack Tab5](https://docs.m5stack.com/en/core/Tab5), off the shelf | [ESP32-S3-BOX / BOX-3](https://github.com/espressif/esp-box) in a 3D-printed Game Boy Color style shell with a custom PCB |
| Chip | ESP32-P4, 2× RISC-V @ 360 MHz, 32 MB PSRAM | ESP32-S3, 2× Xtensa LX7 @ 240 MHz, PSRAM |
| Screen | 5" 1280x720 touch | 2.4" 320x240 touch |
| Controls | touch gamepad, USB gamepads / keyboards / mice | d-pad, A / B / X / Y, Start / Select, haptics |
| Systems | everything on the right, plus SNES, GBA, Sega 32X, ScummVM, a Windows 95 PC, and native Jedi Knight and Quake | NES, Game Boy / Color, Master System / Game Gear, Genesis, MSX, PICO-8, Doom, Dark Forces, native Metal Gear Solid and The Phantom Menace |
| Web console | [esp-cpp.github.io/tab5-emu](https://esp-cpp.github.io/tab5-emu/) | [esp-cpp.github.io/esp-box-emu](https://esp-cpp.github.io/esp-box-emu/) |

## License

MIT (this project). The cores, OpenJKDF2, quakegeneric, mgs_reversing, psyz,
tpm-decomp, ScummVM and tiny386 are under their own licenses (SeaBIOS, the
PC's BIOS, is not included). No game data is included; it must
come from your own copies of the games.
