#pragma once

#include <cstddef>

/// The firmware's small blocks, in a heap of their own.
///
/// The games need PSRAM in large pieces (the PC core 18 MB). What malloc() and
/// new gave out while a game ran came from above the game's memory, and a
/// block that outlives the game (such as the USB driver's for a gamepad plugged
/// in during it) stayed in the middle of the free PSRAM: 22 MB in one piece
/// became 14, and Windows 95 did not start until a restart.
///
/// From enable() on, malloc(), calloc(), realloc() and new take blocks of up
/// to 4 KB from here (from the general heap when this one is full). free()
/// needs to know nothing: it is one of ESP-IDF's heaps. The cores' own
/// allocations (emu-sdk's memory::alloc) do not come here.
namespace small_heap {
/// At the end of the start: what the start allocates lies together anyway
void enable();
/// Free bytes in it
std::size_t free_bytes();
} // namespace small_heap
