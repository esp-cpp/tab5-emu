# USB link, updates and web console

Everything a computer or phone can do with the Tab5 goes over one USB cable:
watching the screen, copying games, updating the firmware, reading the log. The
code is in [emulink](https://github.com/esp-cpp/emulink), which tab5-emu and
esp-box-emu share. Its README has the commands and the protocol's details.

**Contents:**
[The two USB ports](#the-two-usb-ports) ·
[A request, from the browser to the game](#a-request-from-the-browser-to-the-game) ·
[Who has the SD card](#who-has-the-sd-card) ·
[Updating the firmware](#updating-the-firmware) ·
[Core files](#core-files) ·
[The web console](#the-web-console)

## The two USB ports

```mermaid
flowchart LR
    subgraph c["USB-C: the Tab5 is a device"]
        cdc["Console<br/>(serial port)"]
        ven["Link<br/>(WebUSB)"]
        msc["SD card<br/>(USB drive)"]
    end
    subgraph a["USB-A: the Tab5 is the host"]
        hub["Hubs"]
        pads["Gamepads, keyboards, mice"]
    end
    pc["Computer or phone"] <--> c
    hub --- pads
    a --- hub
```

- **USB-C** carries three functions at once, so the log, the link and the drive
  do not get in each other's way. The descriptor of the link names the web
  console's address. That is why the browser offers the page when the Tab5 is
  plugged in.
- **USB-A** runs at full speed (12 Mbit/s) although the chip could do more:
  devices behind a hub would not work otherwise.
- **Before the firmware is up**, USB-C belongs to the chip's built-in serial
  port, which is also how a first or a rescue flash works.

## A request, from the browser to the game

Messages are frames with a module number, a type, a length and a checksum. A
dispatcher hands each one to its module:

| Module | What |
|---|---|
| 0 | firmware update (OTA) |
| 4 | core dumps |
| 7 | system: chip, partitions, restart |
| 8 | tasks and memory |
| 0x20 | the emulator: status, games, buttons, touch, states, screenshots, files, settings |

The first four are ESPP's and look the same on every device that uses them. The
last is this project's.

```mermaid
sequenceDiagram
    participant H as emulink or web console
    participant D as Link task, CPU 1
    participant M as Main loop, CPU 0
    participant G as Cart and core
    H->>D: SAVE, slot 2
    D->>M: into the main loop's queue
    Note over M: between two run() calls
    M->>G: pause, save_state(), go on
    G-->>M: done, or why not
    M-->>D: result
    D-->>H: ok, or the reason in words
```

Whatever touches the game is done by the main loop, between two frames. So no
request can catch the game in the middle of something. Buttons and touches are
the exception: they are only noted, and the game reads them like those of a
gamepad. While the pause menu is open the main loop waits for the player, and
such requests fail with "the device is busy".

## Who has the SD card

A card with one file system must not be written by two computers. So it belongs
either to the Tab5 or to the PC, and changes hands only when asked, by the
launcher's "USB drive" switch or `emulink drive on` / `off`:

```mermaid
flowchart LR
    t["The Tab5 has it:<br/>games can run"]
    p["The PC has it:<br/>no games, but console<br/>and link stay up"]
    t -- "USB drive on<br/>(not while a game runs)" --> p
    p -- "ejected on the PC,<br/>then USB drive off" --> t
```

To copy a few files, nothing needs to change hands: the link's file requests
work while the Tab5 has the card.

## Updating the firmware

The flash has two slots for the emulator. An update writes the one that is not
running, and only then switches over.

```mermaid
sequenceDiagram
    participant H as emulink ota
    participant F as Running firmware
    participant B as Bootloader
    participant N as New firmware
    H->>F: core files that differ (to the SD card)
    H->>F: begin: size of the image
    Note over F: refused while a game runs<br/>or the PC has the SD card
    loop until all is there
        H->>F: a piece
        Note over F: goes to the other slot,<br/>progress on the screen
    end
    H->>F: finish
    Note over F: check the image
    F->>B: restart into the other slot
    B->>N: start it, on trial
    alt it comes up
        Note over N: marks itself good
    else it resets before that
        B->>F: back to the old firmware
    end
```

- **From the web console** it is the same without the first step. It opens
  ESPP's update page, which sends the firmware only.
- **An image must be able to update itself in turn.** Each firmware says so at a
  fixed place in its image. Anything else is refused, since it would leave the
  Tab5 without a way to update over USB.
- **The bootloader and the partition table** cannot be changed this way. That
  takes `idf.py flash` or the web console's Full flash, both through the chip's
  own download mode.
- **Older Tab5s** may still have the layout with a small updater app in the
  second slot (`updater/`). They update through it until they are flashed once
  over the cable (see [the README](../README.md#updates-over-usb)).

## Core files

The firmware and the [cores](CORES.md) are separate files. A build lists its core
files with their hashes, so that only those that differ from the card's need to be
copied:

| | Copies the build's cores |
|---|---|
| `emulink ota` | yes, before the firmware |
| `emulink cores` | yes, only them |
| Web console: Full flash of the published build | yes, afterwards |
| Web console: Update firmware | yes, once the new firmware runs (**My own build**: no, the System tab can copy a build's `cores` folder) |

The web console's System tab offers to copy cores when one is missing, and, on a
Tab5 that runs the published build, when one is another build's.

`emulink cores <file>.core` puts a single core on the card, without a new
firmware. What it needs to know:

- a core built with a newer SDK than the firmware's is refused when it is
  started;
- **save states of Metal Gear Solid and The Phantom Menace load only in the core
  that wrote them** or one built from the same sources
  ([why](PLAYSTATION.md#save-states)), and may not load after a firmware update
  either. Save in the game, to the memory card, before replacing
  one of these.

## The web console

[esp-cpp.github.io/tab5-emu](https://esp-cpp.github.io/tab5-emu/) is a page of
plain HTML and JavaScript, without a server behind it. The browser talks to the
Tab5 itself.

```mermaid
flowchart LR
    subgraph gh["GitHub"]
        main["main branch"] --> ci["Build"] --> site["Pages: the console's page,<br/>firmware/latest/"]
    end
    subgraph br["Browser"]
        page["The page"]
    end
    subgraph t["Tab5"]
        lk["Link (WebUSB)"]
        se["Console (Web Serial)"]
        rom["Download mode<br/>(chip's ROM)"]
    end
    site --> page
    page <--> lk
    page <--> se
    page -- "Full flash (esptool-js)" --> rom
```

- **Most tabs** use the link, with the same requests as `emulink`. Only one
  program can have it at a time.
- **Full flash** writes a complete build, which also repairs a Tab5 that no
  longer starts. It checks the images first: right chip, nothing overlapping,
  settings (NVS) not touched.
- **After each merge to `main`**, the workflows build the firmware and publish it
  next to the page.
