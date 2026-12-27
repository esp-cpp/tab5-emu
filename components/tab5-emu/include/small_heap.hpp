#pragma once

#include <cstddef>

/// Small blocks of PSRAM, in a heap of their own.
///
/// The games need PSRAM in large pieces (the PC core 18 MB). What was given out
/// while a game ran came from above the game's memory, and a block that
/// outlives the game (such as the USB driver's data about a gamepad plugged in
/// during it: some 15 blocks of 28 to 512 bytes) stayed in the middle of the
/// free PSRAM: 22 MB in one piece became 13, and Windows 95 did not start until
/// a restart.
///
/// From enable() on, blocks of up to 4 KB that would be in PSRAM come from here
/// (from the general heap when this one is full), whoever asks and however:
/// malloc() and new, or ESP-IDF's heap_caps_*(). free() needs to know nothing:
/// it is one of ESP-IDF's heaps.
namespace small_heap {
/// At the end of the start: what the start allocates lies together anyway
void enable();
/// Free bytes in it
std::size_t free_bytes();
} // namespace small_heap
