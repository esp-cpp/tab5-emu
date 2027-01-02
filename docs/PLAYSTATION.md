# The PlayStation games

*Metal Gear Solid* and *Star Wars Episode I: The Phantom Menace* are not
emulated. Their own program code runs on the Tab5 as RISC-V code. Only the
machine around it is software: the PlayStation's drawing, sound, 3D maths and
disc drive. This page shows how. The games' setup and status are in the README
files of [components/mgs](../components/mgs/README.md) and
[components/tpm](../components/tpm/README.md).

**Contents:**
[Two ways to the same goal](#two-ways-to-the-same-goal) ·
[psyz, the PlayStation in software](#psyz-the-playstation-in-software) ·
[Drawing a frame on two CPUs](#drawing-a-frame-on-two-cpus) ·
[Metal Gear Solid](#metal-gear-solid) ·
[The Phantom Menace](#the-phantom-menace) ·
[Save states](#save-states)

## Two ways to the same goal

```mermaid
flowchart TB
    subgraph mgs["Metal Gear Solid"]
        m1["mgs_reversing: the game as C source"] --> m2["Compiled for RISC-V"]
        m3["Port layer: threads, vblank, disc"] --> m2
        m2 --> m4["Calls the PlayStation SDK's functions<br/>(PSY-Q), which psyz provides"]
    end
    subgraph tpm["The Phantom Menace"]
        t1["tpm-decomp: the game as C source"] --> t2["Compiled for RISC-V"]
        t3["The player's disc: the SDK's functions<br/>and the start code"] --> t4["Translated to RISC-V<br/>when the game starts"]
        t2 <--> t4
        t4 --> t5["Runtime: the PlayStation's BIOS,<br/>interrupts, DMA, disc, GPU ports"]
    end
    m4 --> psyz["psyz: drawing, sound, 3D maths"]
    t5 --> psyz
    disc1["Data from the player's disc,<br/>as files"] --> mgs
    disc2["Data from the player's disc,<br/>one image"] --> tpm
```

- **Metal Gear Solid** had a decompilation already, made by the FoxdieTeam. The
  main program is complete, and 56 of the 96 stages have their own code too. The
  C source calls Sony's SDK, and the port supplies functions of the same names.
  The seam is the SDK.
- **The Phantom Menace** had none, so it first ran as a pure translation of the
  program on the disc. All 869 functions of the game are C by now. Sony's
  library functions are still translated, and work on a model of the hardware.
  The seam is the hardware.

Both need the player's own disc: stages, models, sound, speech and text come
from there.

## psyz, the PlayStation in software

[psyz](https://github.com/esp-cpp/psyz) stands in for the chips. It is
[Xeeynamo's](https://github.com/Xeeynamo/psyz), by way of
[davidmonterocrespo24's](https://github.com/davidmonterocrespo24/psyz) ESP32
port, with the drawing made faster here:

| Chip | What it did | Here |
|---|---|---|
| GPU | draws triangles and rectangles into 1 MB of video memory (VRAM) | a software rasterizer, with the console's own arithmetic |
| GTE | rotates and projects points | the same arithmetic in C |
| SPU | plays 24 voices | a mixer at 44.1 kHz |

The rasterizer is where most of the time goes, and it is why the frame rate is
what it is.

## Drawing a frame on two CPUs

The console's GPU worked beside its CPU: the game wrote a list of drawing
commands and went on. This is still so. The game on CPU 0 fills a list, while
CPU 1 draws the one before.

```mermaid
flowchart TB
    game["CPU 0: the game<br/>makes the next frame's list"]
    list["List of drawing commands"]
    lead["CPU 1: drawing task<br/>reads the list, draws most bands"]
    help["CPU 0: helper<br/>draws bands when the game waits"]
    vram["Video memory<br/>1024 x 512, in PSRAM"]
    conv["CPU 1: the part to be shown,<br/>in the firmware's colour format"]
    vid["CPU 1: firmware's video task"]
    game --> list --> lead
    lead -- "hands out bands" --> help
    lead --> vram
    help --> vram
    vram --> conv --> vid
```

**Front to back.** The console draws from the back to the front, each thing over
the ones before. In The Phantom Menace a third of all pixels are covered again,
in some levels two thirds. With the whole list at hand, the rasterizer goes the
other way:

```mermaid
flowchart TB
    a["The game's list,<br/>back to front"]
    b["Go through it from the END:<br/>solid things, only where<br/>nothing nearer is drawn yet"]
    c["A bit per pixel<br/>says what is covered"]
    d["Then the see-through things,<br/>in the list's order"]
    e["The same picture,<br/>to the last bit"]
    a --> b --> d --> e
    b <--> c
    c --> d
```

Where the order matters, it falls back to drawing in order. An example is a
primitive that reads the picture it draws to, as Metal Gear Solid's blur
effects do.

**Bands.** The picture is cut into bands of 16 rows, which do not depend on each
other. The drawing task takes them from the top, up to three at a time. The
helper takes them from the bottom, one by one. It has a lower priority than the
game, so it only uses time that would be lost. Narrow bands also keep the rows
being worked on in the L2 cache. That matters as much as the second CPU,
because PSRAM is slow in comparison.

**Clearing the screen.** Front to back there is little to clear: the background
colour only goes where the list has left something uncovered. (Metal Gear Solid
clears before it sends the list, so its clearing waits for that.) Other large
fills go to the PPA, the chip's 2D engine.

**Colours.** Video memory has red and blue the other way round from what the
firmware takes. The CPU's vector unit converts eight pixels at a time
([bgr555.S](https://github.com/esp-cpp/mgs_reversing/blob/esp32p4/sdk/bgr555.S)). It is compared with a plain loop
once, over all 65536 values, and the plain loop is used if they differ.

## Metal Gear Solid

```mermaid
flowchart TB
    subgraph src["mgs_reversing/source"]
        gamecode["Game, stages, menus, sound driver"]
        mts["mts: the game's own scheduler"]
    end
    subgraph port["mgs_reversing/port"]
        th["Threads"]
        vbl["Vertical blank,<br/>about 60 times a second"]
        cd["Virtual disc drive:<br/>files, read ahead"]
    end
    subgraph glue["mgs_reversing/sdk"]
        eng["Start, pause, states"]
        plat["Buttons, sound, display"]
    end
    gamecode --> mts --> th
    vbl --> mts
    gamecode --> psyz2["psyz"]
    gamecode --> cd
    eng --> th
    plat --> psyz2
```

- **Threads.** The game has its own scheduler, `mts`, which expects threads
  that hand over to each other. Each becomes a FreeRTOS task. All of them are
  on CPU 0, and only one is ever ready to run, as on the console.
- **The vertical blank** was an interrupt on the console's only CPU. Here it is a
  task on the same CPU as the game, with a higher priority. It must not be on
  the other CPU: there it raced with the scheduler, and a thread could run
  twice.
- **The disc** is a folder of files. A task on CPU 1 reads ahead, so that
  streamed speech does not stop.

| CPU 0 | Priority | CPU 1 | Priority |
|---|---|---|---|
| vertical blank, sound interrupt | 10 | picture to the display | 6 |
| sound mixer | 7 | read-ahead from the card | 5 |
| the game's threads | 5 | drawing | 4 |
| drawing helper | 4 | log lines | 1 |

The helper is lifted above the game (to 6) when the drawing task waits for its
last band.

## The Phantom Menace

What happens in the second before the game appears:

```mermaid
flowchart TB
    a["Find the disc image (.bin) in the game's folder"] --> b["Read SLUS_008.84 from it"]
    b --> c{"The USA version,<br/>Rev 1?"}
    c -- no --> x["Refused, with the reason"]
    c -- yes --> d["Copy the program to the console's RAM<br/>(2 MB in the core's memory)"]
    d --> e["Translate MIPS to RISC-V:<br/>half a megabyte of code,<br/>about a second"]
    e --> f["Put the C functions in place<br/>of the translated ones"]
    f --> g["Start"]
```

- **Pointers are real.** The game's memory is at a fixed address, chosen so that
  the console's addresses and the Tab5's differ only in their upper bits. So C
  code, translated code and data share the same structures without conversion.
- **Either kind of code calls the other** at the cost of a few register moves.
  This allowed the change to C one function at a time, with a game that worked
  after every step. A test runs both versions of a function from the same memory
  and compares what they did. (Functions that talk to the hardware cannot be run
  twice, and were checked by reading.)
- **Time.** The runtime moves the console's clock on at the ends of loops, and
  where the game waits. There it delivers the vertical blank, the disc's data
  and other interrupts.
- **Movies** are decoded natively, with their sound: from the disc's bits
  straight to the pixels.
- **The [ESP32-S3-BOX](https://github.com/esp-cpp/esp-box-emu)** runs the same
  source, but interprets Sony's libraries: it has no room for their translation.

| CPU 0 | Priority | CPU 1 | Priority |
|---|---|---|---|
| sound mixer | 8 | walks the drawing lists | 7 |
| the game | 5 | sound to the output | 7 |
| drawing helper | 4 | picture to the display | 6 |
| | | drawing | 4 |
| | | status report | 1 |

If the drawing falls too far behind, up to two frames in a row are not drawn, so
that the game keeps its speed.

The translator, the runtime and the way functions are checked are described in
[tpm-decomp](https://github.com/esp-cpp/tpm-decomp/blob/main/recomp/README.md).

## Save states

An emulator's state is a tidy list of registers and memory. These two are
running programs, with threads stopped in the middle of functions and memory
full of addresses. So a state holds exactly that:

| Part of the file | What for |
|---|---|
| Header | which build of the core wrote it, and where everything was |
| The game's variables | |
| The console's memory | RAM, video memory, the sound chip |
| Threads | their stacks and registers: where each goes on |
| Checksum | (Metal Gear Solid only) a damaged file is noticed |

It fits only if every address in it is right again. This is why:

- the core always runs at the same address ([core window](ARCHITECTURE.md#memory));
- the console's memory is one block at a fixed place, not many small ones;
- a state is refused by another version of the core, where functions are
  elsewhere, and by a firmware that has the block at another address. Both games
  put their block at a full megabyte, so that most firmware updates do not move
  it;
- the same sources give the same program, byte for byte, in every folder and on
  every computer
  ([how](https://github.com/esp-cpp/emu-sdk#building-a-core)). So an update that
  does not touch these games leaves their states usable, whoever built it.

**Progress that should last goes on the memory card**, by saving in the
game itself.

Loading one while the game runs, for Metal Gear Solid:

```mermaid
sequenceDiagram
    participant M as Pause menu
    participant E as Port
    participant G as Game's threads
    M->>E: load(file)
    Note over E: check build, addresses, size.<br/>Anything wrong: refused, and the<br/>running game is untouched
    E->>G: wait until each is at a place where it can be stopped
    Note over E: allocate all that is needed
    E->>G: remove the threads
    Note over E: set aside this run's own handles<br/>(tasks, locks, files)
    Note over E: read the memory from the file,<br/>compare the checksum
    Note over E: put this run's handles back
    E->>G: make the threads again, with the state's stacks and registers
    Note over E: connect buttons and read-ahead
    E-->>M: done
```

The checksum can only be compared when the memory is already overwritten. If it is
wrong, the running game cannot go on, and the player is told to start it again.

The Phantom Menace has one game thread, which makes it simpler. The thread waits
on a small spare stack while its memory is replaced, and then jumps to where the
state was saved.

Two lessons are built in:

- **The top of a thread's stack belongs to FreeRTOS**: thread-local variables and
  the place for floating-point registers. It is not part of a state. When it
  was, the game stopped with a stack overflow after a restart.
- **A state may be loaded before the game has set anything up**, because the
  launcher does it right after the start. So whatever the game normally
  prepares, such as where the buttons go, must be in the state or be done by the
  load.
