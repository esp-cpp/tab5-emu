// The PlayStation games' frames in the firmware's colours: BGR555 (VRAM's, the
// mask bit ignored) to RGB565, green's top bit repeated into the new low one.
// For MGS's core and TPM's (../../tpm/sdk): each converts what it shows, on the
// CPU that draws.
//
// Eight pixels a step on the P4's vector unit (PIE: bgr555.S), if it gives the
// plain loop's result for every value there is. That is looked at once: its
// instructions are documented thinly, and a wrong one would be in every frame.
#include "tab5-emu.hpp"

#include <cstdio>

extern "C" void psx_bgr555_to_rgb565_pie(const uint16_t *src, uint16_t *dst, size_t groups);

namespace {
void convert_plain(const uint16_t *src, uint16_t *dst, size_t n) {
  for (size_t i = 0; i < n; i++) {
    const unsigned v = src[i], r = v & 0x1F, g = (v >> 5) & 0x1F, b = (v >> 10) & 0x1F;
    dst[i] = static_cast<uint16_t>((r << 11) | (((g << 1) | (g >> 4)) << 5) | b);
  }
}

bool vector_is_exact() {
  constexpr unsigned kValues = 65536, kPart = 1024;
  auto *src = static_cast<uint16_t *>(emu::sdk::memory::alloc(3 * kPart * 2, emu::sdk::memory::Kind::Psram, 16));
  if (!src) {
    return false;
  }
  uint16_t *const plain = src + kPart, *const vector = plain + kPart;
  bool same = true;
  for (unsigned at = 0; same && at < kValues; at += kPart) {
    for (unsigned i = 0; i < kPart; i++) {
      src[i] = static_cast<uint16_t>(at + i);
    }
    convert_plain(src, plain, kPart);
    psx_bgr555_to_rgb565_pie(src, vector, kPart / 8);
    same = memcmp(plain, vector, kPart * 2) == 0;
  }
  emu::sdk::memory::free(src);
  printf("[video] colours: %s\n", same ? "on the vector unit" : "the vector unit differs, plain code");
  return same;
}
} // namespace

void Tab5Emu::bgr555_to_rgb565(const uint16_t *src, uint16_t *dst, size_t n) {
  static const bool vector = vector_is_exact();
  const auto s = reinterpret_cast<uintptr_t>(src), d = reinterpret_cast<uintptr_t>(dst);
  // (both on 16 bytes: it loads and stores no other way)
  const size_t groups = vector && ((s | d) & 15) == 0 ? n / 8 : 0;
  if (groups) {
    psx_bgr555_to_rgb565_pie(src, dst, groups);
  }
  convert_plain(src + groups * 8, dst + groups * 8, n - groups * 8);
}
