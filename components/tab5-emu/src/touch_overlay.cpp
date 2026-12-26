// Touch controls: a game's own sticks and buttons, or a virtual gamepad laid
// out from the game's VirtualGamepad; the fingers on them; and their overlay,
// drawn while touch is the only input.
//
// The panel scans out the frame buffer the PPA draws the game into, so the
// overlay is drawn where it cannot flicker, each pixel written once:
// - in the side bars, which the picture never covers, straight into the frame
//   buffer, when what they show changes;
// - over the picture, with the game's pixels: the panel rows of a tile under
//   a control are scaled into a cell buffer, the overlay blended in, and the
//   cell copied to the frame buffer (blit_tile_overlay); or, for a picture scaled
//   up less than kStagingMaxScale, blended into the tile before the PPA
//   scales it (at the staging frame's resolution: cheaper, and as sharp).
#include "tab5-emu.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>

#include <esp_cache.h>

#include "lvgl.h"

namespace {
constexpr int kTrackRadius = 160; // a finger moves at most this far between two touch updates
constexpr float kButtonHitScale = 1.15f;
constexpr int kBarStrip = 40; // side bar columns composed at a time (in the tile buffer)
constexpr float kStagingMaxScale = 2.0f; // pictures scaled up less are overlaid before the scaling

// a UTF-8 string's next code point
uint32_t next_code_point(const char *&s) {
  const auto *u = reinterpret_cast<const uint8_t *>(s);
  uint32_t c = *u++;
  int more = 0;
  if (c >= 0xF0) {
    c &= 0x07;
    more = 3;
  } else if (c >= 0xE0) {
    c &= 0x0F;
    more = 2;
  } else if (c >= 0xC0) {
    c &= 0x1F;
    more = 1;
  }
  while (more-- > 0 && (*u & 0xC0) == 0x80) {
    c = (c << 6) | (*u++ & 0x3F);
  }
  s = reinterpret_cast<const char *>(u);
  return c;
}

// the built-in font closest to (not above, if one is) `px` pixels
const lv_font_t *label_font(float px) {
  if (px >= 32.0f) return &lv_font_montserrat_32;
  if (px >= 24.0f) return &lv_font_montserrat_24;
  if (px >= 20.0f) return &lv_font_montserrat_20;
  if (px >= 16.0f) return &lv_font_montserrat_16;
  return &lv_font_montserrat_14;
}

int clampi(int v, int lo, int hi) { return std::max(lo, std::min(v, hi)); }

// distance from (x, y) to the segment (ax, ay)-(bx, by)
float segment_distance(float x, float y, float ax, float ay, float bx, float by) {
  const float vx = bx - ax, vy = by - ay, wx = x - ax, wy = y - ay;
  const float t = std::clamp((wx * vx + wy * vy) / std::max(1e-6f, vx * vx + vy * vy), 0.0f, 1.0f);
  return std::hypot(wx - t * vx, wy - t * vy);
}

using Mask = Tab5Emu::OverlayMask;

// a mask's runs from a row-major alpha canvas (m.w x m.h)
void runs_from_canvas(Mask &m, const uint8_t *canvas) {
  m.runs.clear();
  m.alpha.clear();
  for (int y = 0; y < m.h; y++) {
    bool in_run = false;
    for (int x = 0; x < m.w; x++) {
      const uint8_t a = canvas[y * m.w + x];
      if (a && !in_run) {
        m.runs.push_back({static_cast<int16_t>(y), static_cast<int16_t>(x), 0, static_cast<uint32_t>(m.alpha.size())});
        in_run = true;
      }
      if (a) {
        m.alpha.push_back(a);
        m.runs.back().len++;
      } else {
        in_run = false;
      }
    }
  }
}

// An anti-aliased mask of a shape centred in it: inside(X, Y) is how far the
// point (X, Y) screen pixels from the centre is inside the shape's edge (in
// screen pixels; negative outside). A mask pixel is sx x sy screen pixels;
// `extent` (screen pixels) bounds the shape.
template <typename F> void make_field_mask(Mask &m, float extent, float sx, float sy, F inside) {
  const int hx = static_cast<int>(std::ceil(extent / sx)) + 1, hy = static_cast<int>(std::ceil(extent / sy)) + 1;
  const float aa = std::max(1.0f, std::max(sx, sy));
  m.w = static_cast<int16_t>(2 * hx + 1);
  m.h = static_cast<int16_t>(2 * hy + 1);
  m.runs.clear();
  m.alpha.clear();
  for (int j = -hy; j <= hy; j++) {
    bool in_run = false;
    for (int i = -hx; i <= hx; i++) {
      const float c = inside(i * sx, j * sy) / aa + 0.5f;
      const uint8_t a = static_cast<uint8_t>(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
      if (a && !in_run) {
        m.runs.push_back(
            {static_cast<int16_t>(j + hy), static_cast<int16_t>(i + hx), 0, static_cast<uint32_t>(m.alpha.size())});
        in_run = true;
      }
      if (a) {
        m.alpha.push_back(a);
        m.runs.back().len++;
      } else {
        in_run = false;
      }
    }
  }
}

// a shape label ("circle", "cross", "triangle", "square"), `size` screen pixels across
void make_shape_mask(Mask &m, const char *shape, float size, float thickness, float sx, float sy) {
  const float t = thickness / 2.0f;
  if (!strcmp(shape, "circle")) {
    const float r = size * 0.38f;
    make_field_mask(m, r + t + 1, sx, sy, [=](float x, float y) { return t - std::fabs(std::hypot(x, y) - r); });
    return;
  }
  struct Seg {
    float ax, ay, bx, by;
  };
  std::array<Seg, 4> segs{};
  size_t n = 0;
  if (!strcmp(shape, "cross")) {
    const float a = size * 0.32f;
    segs[n++] = {-a, -a, a, a};
    segs[n++] = {-a, a, a, -a};
  } else if (!strcmp(shape, "triangle")) {
    const float r = size * 0.42f, c = 0.866f * r;
    segs[n++] = {0, -r, c, r / 2};
    segs[n++] = {c, r / 2, -c, r / 2};
    segs[n++] = {-c, r / 2, 0, -r};
  } else { // square
    const float a = size * 0.30f;
    segs[n++] = {-a, -a, a, -a};
    segs[n++] = {a, -a, a, a};
    segs[n++] = {a, a, -a, a};
    segs[n++] = {-a, a, -a, -a};
  }
  make_field_mask(m, size * 0.45f + t + 1, sx, sy, [&](float x, float y) {
    float d = 1e9f;
    for (size_t k = 0; k < n; k++) {
      d = std::min(d, segment_distance(x, y, segs[k].ax, segs[k].ay, segs[k].bx, segs[k].by));
    }
    return t - d;
  });
}

// text in one of LVGL's built-in fonts, into a row-major canvas (w x h): the
// glyphs' bitmaps read straight from the font's tables (no LVGL drawing, so no
// LVGL lock on the video task)
std::vector<uint8_t, PsramAllocator<uint8_t>> render_text(const char *text, const lv_font_t *font, int &w, int &h) {
  const int line_h = lv_font_get_line_height(font);
  const int base = font->base_line;
  int width = 0;
  for (const char *s = text; *s;) {
    const uint32_t c = next_code_point(s);
    const char *peek = s;
    const uint32_t next = *peek ? next_code_point(peek) : 0;
    lv_font_glyph_dsc_t g{};
    if (lv_font_get_glyph_dsc(font, &g, c, next)) {
      width += g.adv_w;
    }
  }
  w = std::max(1, width);
  h = line_h;
  std::vector<uint8_t, PsramAllocator<uint8_t>> canvas(static_cast<size_t>(w) * h, 0);
  int pen = 0;
  for (const char *s = text; *s;) {
    const uint32_t c = next_code_point(s);
    const char *peek = s;
    const uint32_t next = *peek ? next_code_point(peek) : 0;
    lv_font_glyph_dsc_t g{};
    if (!lv_font_get_glyph_dsc(font, &g, c, next)) {
      continue;
    }
    g.req_raw_bitmap = 1;
    const auto *raw = static_cast<const uint8_t *>(g.box_w && g.box_h ? lv_font_get_glyph_static_bitmap(&g) : nullptr);
    const int bpp = g.format == LV_FONT_GLYPH_FORMAT_A1   ? 1
                    : g.format == LV_FONT_GLYPH_FORMAT_A2 ? 2
                    : g.format == LV_FONT_GLYPH_FORMAT_A4 ? 4
                    : g.format == LV_FONT_GLYPH_FORMAT_A8 ? 8
                                                          : 0;
    if (raw && bpp) {
      const int gx = pen + g.ofs_x;
      const int gy = (line_h - base) - g.box_h - g.ofs_y;
      const int max_v = (1 << bpp) - 1;
      for (int y = 0; y < g.box_h; y++) {
        for (int x = 0; x < g.box_w; x++) {
          // rows packed continuously (stride 0), or each from a byte boundary
          const uint32_t bit = g.stride ? y * g.stride * 8u + x * bpp : (y * g.box_w + x) * bpp;
          const int v = (raw[bit >> 3] >> (8 - bpp - (bit & 7))) & max_v;
          const int cx = gx + x, cy = gy + y;
          if (v && cx >= 0 && cx < w && cy >= 0 && cy < h) {
            canvas[cy * w + cx] = std::max<uint8_t>(canvas[cy * w + cx], v * 255 / max_v);
          }
        }
      }
    }
    pen += g.adv_w;
  }
  return canvas;
}
} // namespace

// ---------------------------------------------------------------------------
// masks
// ---------------------------------------------------------------------------

void Tab5Emu::make_ring_mask(OverlayMask &m, float r, float thickness, float sx, float sy) {
  const float t = thickness / 2.0f;
  make_field_mask(m, r + t + 1, sx, sy, [=](float x, float y) { return t - std::fabs(std::hypot(x, y) - r); });
}

void Tab5Emu::make_disc_mask(OverlayMask &m, float r, float sx, float sy) {
  make_field_mask(m, r + 1, sx, sy, [=](float x, float y) { return r - std::hypot(x, y); });
}

// a label `px` screen pixels tall (a shape: "#name", see TouchControls), at
// most `max_w` screen pixels wide (shrunk to fit), with mask pixels of
// sx x sy screen pixels
void Tab5Emu::make_label_mask(OverlayMask &m, const char *text, float px, float sx, float sy, float max_w) {
  if (text[0] == '#') {
    make_shape_mask(m, text + 1, px * 1.5f, std::max(2.5f, px * 0.16f), sx, sy);
    return;
  }
  int w = 0, h = 0;
  auto big = render_text(text, label_font(px), w, h);
  const float fit = max_w > 0 && w > max_w ? w / max_w : 1.0f;
  const float fx = sx * fit, fy = sy * fit;
  if (fx <= 1.01f && fy <= 1.01f) {
    m.w = static_cast<int16_t>(w);
    m.h = static_cast<int16_t>(h);
    runs_from_canvas(m, big.data());
    return;
  }
  if (fit == 1.0f && px / sx >= 12.0f) {
    // a font of about px / sx mask pixels: as sharp as the staging frame gets
    const auto canvas = render_text(text, label_font(px / sx), w, h);
    m.w = static_cast<int16_t>(w);
    m.h = static_cast<int16_t>(h);
    runs_from_canvas(m, canvas.data());
    return;
  }
  // drawn at the screen's size and shrunk (to fit, or a picture scaled up a lot)
  m.w = static_cast<int16_t>(std::max(1, static_cast<int>(std::ceil(w / fx))));
  m.h = static_cast<int16_t>(std::max(1, static_cast<int>(std::ceil(h / fy))));
  std::vector<uint8_t, PsramAllocator<uint8_t>> small(static_cast<size_t>(m.w) * m.h, 0);
  for (int y = 0; y < m.h; y++) {
    const int y0 = static_cast<int>(y * fy), y1 = std::min(h, std::max(y0 + 1, static_cast<int>((y + 1) * fy)));
    for (int x = 0; x < m.w; x++) {
      const int x0 = static_cast<int>(x * fx), x1 = std::min(w, std::max(x0 + 1, static_cast<int>((x + 1) * fx)));
      int sum = 0, count = 0;
      for (int yy = y0; yy < y1; yy++) {
        for (int xx = x0; xx < x1; xx++, count++) {
          sum += big[yy * w + xx];
        }
      }
      // a little bolder than the average: thin strokes would fade out
      small[y * m.w + x] = static_cast<uint8_t>(std::min(255, count ? sum * 5 / (4 * count) : 0));
    }
  }
  runs_from_canvas(m, small.data());
}

// The overlay's masks for the controls: at the screen's resolution, and with
// `staging` at the staging frame's too (a mask pixel sx x sy screen pixels).
// The video task's, when the controls or the picture's scale changed.
void Tab5Emu::build_overlay_masks(const TouchControls &c, float sx, float sy, bool staging) {
  overlay_masks_.clear();
  overlay_masks_.reserve((staging ? 16 : 8) * (c.num_buttons + c.num_sticks + 2));
  button_masks_ = {};
  stick_masks_ = {};
  dpad_masks_ = {};
  auto add = [this]() -> int16_t {
    overlay_masks_.emplace_back();
    return static_cast<int16_t>(overlay_masks_.size() - 1);
  };
  auto set = [&](MaskSet &ms, float mx, float my, float r, float knob, const char *label, float label_px,
                 bool arrows) {
    // (a picture scaled up a lot: at least 1.6 / 3 of its pixels, or the
    // rings fade into it)
    const float s = std::max(mx, my);
    const float thin = std::max(3.0f, 1.6f * s), thick = std::max(7.0f, 3.0f * s);
    make_ring_mask(overlay_masks_[ms.shadow = add()], r, thick, mx, my);
    make_ring_mask(overlay_masks_[ms.ring = add()], r, thin, mx, my);
    make_disc_mask(overlay_masks_[ms.fill = add()], std::max(3.0f, knob > 0 ? knob : r - 3), mx, my);
    if (knob > 0) {
      make_ring_mask(overlay_masks_[ms.knob_ring = add()], knob, thin, mx, my);
    }
    if (label) {
      // inside the ring (a stick's label: inside its knob's travel); at least
      // six of the picture's pixels tall
      make_label_mask(overlay_masks_[ms.label = add()], label, std::max(label_px, 6.0f * my), mx, my,
                      2 * r - (knob > 0 ? 24 : 12));
    }
    if (arrows) {
      const char *glyphs[4] = {LV_SYMBOL_UP, LV_SYMBOL_DOWN, LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT};
      for (int k = 0; k < 4; k++) {
        make_label_mask(overlay_masks_[ms.arrow[k] = add()], glyphs[k], std::clamp(r * 0.24f, 14.0f, 24.0f), mx, my,
                        0.0f);
      }
    }
  };
  auto masks = [&](ControlMasks &cm, float r, float knob, const char *label, float label_px, bool arrows = false) {
    set(cm.screen, 1.0f, 1.0f, r, knob, label, label_px, arrows);
    if (staging) {
      set(cm.staging, sx, sy, r, knob, label, label_px, arrows);
    }
  };
  // ~20 px labels, smaller in small buttons
  auto label_px = [](float r) { return std::clamp(r * 0.55f, 12.0f, 20.0f); };
  for (size_t i = 0; i < c.num_buttons && i < TouchControls::MAX_BUTTONS; i++) {
    const auto &b = c.buttons[i];
    masks(button_masks_[i], b.r, 0.0f, b.label, label_px(b.r));
  }
  for (size_t i = 0; i < c.num_sticks && i < TouchControls::MAX_STICKS; i++) {
    const auto &st = c.sticks[i];
    masks(stick_masks_[i], st.radius, std::max(6.0f, st.radius * 0.4f), st.label, 20.0f);
  }
  if (c.dpad.present) {
    masks(dpad_masks_, c.dpad.r, std::max(6.0f, c.dpad.r * 0.26f), nullptr, 0.0f, true);
  }
}

// ---------------------------------------------------------------------------
// the controls
// ---------------------------------------------------------------------------

void Tab5Emu::set_touch_controls(const TouchControls &controls) {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  touch_controls_ = controls;
  touch_pad_layout_ = false;
  touch_controls_version_++;
  release_fingers_locked();
  update_touch_locked();
}

void Tab5Emu::set_touch_controls_mode(TouchControls::Mode mode) {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  if (touch_controls_.mode == mode) {
    return;
  }
  touch_controls_.mode = mode;
  touch_controls_version_++;
  release_fingers_locked();
  update_touch_locked();
}

void Tab5Emu::set_touch_gamepad(const VirtualGamepad &pad) {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  touch_pad_spec_ = pad;
  touch_pad_layout_ = true;
  touch_controls_ = make_gamepad_layout(pad, display_width_, TouchControls::Mode::GAMEPAD);
  touch_layout_width_ = display_width_;
  touch_controls_version_++;
  release_fingers_locked();
  update_touch_locked();
}

// The virtual gamepad around a picture `pic_w` wide, centred: in the side
// bars where they are wide enough; where they are not, the controls keep
// their size and their distance from the screen's edges, partly over the
// picture.
TouchControls Tab5Emu::make_gamepad_layout(const VirtualGamepad &pad, size_t pic_w, TouchControls::Mode mode) {
  using B = GamepadState::Button;
  constexpr int W = static_cast<int>(lcd_width()), H = static_cast<int>(lcd_height());
  const int bar = std::max(0, (W - static_cast<int>(pic_w)) / 2);
  const int half = bar / 2;
  TouchControls t{};
  t.mode = mode;
  auto button = [&](int x, int y, int r, const char *label, int8_t b, int hit) {
    if (t.num_buttons >= TouchControls::MAX_BUTTONS) return;
    t.buttons[t.num_buttons++] = {.x = static_cast<int16_t>(x),
                                  .y = static_cast<int16_t>(y),
                                  .r = static_cast<int16_t>(r),
                                  .label = label,
                                  .gamepad_button = b,
                                  .hit_r = static_cast<int16_t>(hit)};
  };
  // the face buttons' cluster: its extent from its centre is `ext` x r
  const size_t n = std::min<size_t>(pad.num_face, pad.face.size());
  const float ext = pad.style == VirtualGamepad::FaceStyle::PAIR ? 1.98f // spacing 1.4 r, 0.7 of it along each axis
                                                                 : 2.6f; // DIAMOND / ROW: spacing 1.6 r
  const int dpad_r = clampi(half - 10, 90, 115);
  const int face_r = clampi(static_cast<int>((half - 6) / ext), 38, 46);
  const int face_ext = static_cast<int>(ext * face_r);
  // the d-pad's and the face buttons' centres: the bars' middles, or (bars
  // too narrow) as close to the screen's edges as they fit
  const int lx = std::max(half, dpad_r + 16);
  const int rx = W - std::max(half, face_ext + 16);
  const int cy = 440;
  t.dpad = {.present = true,
            .x = static_cast<int16_t>(lx),
            .y = static_cast<int16_t>(cy),
            .r = static_cast<int16_t>(dpad_r),
            .x0 = 0,
            .y0 = 0,
            .x1 = static_cast<int16_t>(std::max(lx + dpad_r + 40, W / 3)),
            .y1 = static_cast<int16_t>(H)};
  // a face button takes the fingers around it (the nearest one wins)
  const int face_hit = face_ext + face_r;
  auto face = [&](size_t i, int x, int y) {
    button(x, y, face_r, pad.face[i].label, static_cast<int8_t>(pad.face[i].button), face_hit);
  };
  const int d = face_r * 16 / 10;
  switch (pad.style) {
  case VirtualGamepad::FaceStyle::PAIR: {
    const int o = face_r * 98 / 100; // 0.7 x 1.4 r
    if (n > 0) face(0, rx - o, cy + o);
    if (n > 1) face(1, rx + o, cy - o);
    break;
  }
  case VirtualGamepad::FaceStyle::ROW:
    // a diagonal row, lower left to upper right (where the thumb sweeps)
    // (2.2 r apart: 1.56 r along each axis)
    if (n >= 3) {
      const int o = face_r * 156 / 100;
      for (size_t i = 0; i < 3; i++) face(i, rx + (static_cast<int>(i) - 1) * o, cy - (static_cast<int>(i) - 1) * o);
    } else {
      const int o = face_r * 78 / 100;
      for (size_t i = 0; i < n; i++) face(i, rx + (2 * static_cast<int>(i) - 1) * o, cy - (2 * static_cast<int>(i) - 1) * o);
    }
    break;
  case VirtualGamepad::FaceStyle::DIAMOND:
    if (n > 0) face(0, rx + d, cy);
    if (n > 1) face(1, rx, cy + d);
    if (n > 2) face(2, rx, cy - d);
    if (n > 3) face(3, rx - d, cy);
    break;
  }
  // shoulders above them, and the triggers above those
  const int sh_r = clampi(half / 2 - 6, 32, 38);
  const int sh_y = pad.l2 || pad.r2 ? 215 : 190;
  const int tr_y = sh_y - 2 * sh_r - 14;
  if (pad.l) button(lx, sh_y, sh_r, pad.l, static_cast<int8_t>(B::L), sh_r * 3 / 2);
  if (pad.r) button(rx, sh_y, sh_r, pad.r, static_cast<int8_t>(B::R), sh_r * 3 / 2);
  if (pad.l2) button(lx, tr_y, sh_r, pad.l2, static_cast<int8_t>(B::L2), sh_r * 3 / 2);
  if (pad.r2) button(rx, tr_y, sh_r, pad.r2, static_cast<int8_t>(B::R2), sh_r * 3 / 2);
  // Select / Start below
  const int ss_r = clampi(half / 2 - 6, 30, 34);
  const int ss_y = H - ss_r - 46;
  if (pad.select) button(lx, ss_y, ss_r, pad.select, static_cast<int8_t>(B::SELECT), ss_r * 3 / 2);
  if (pad.start) button(rx, ss_y, ss_r, pad.start, static_cast<int8_t>(B::START), ss_r * 3 / 2);
  // the pause menu, where the hot corner is
  button(W - 40, 40, 24, LV_SYMBOL_PAUSE, TouchControls::MENU, 56);
  return t;
}

TouchControls::Mode Tab5Emu::touch_controls_mode() const {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  return touch_controls_.mode;
}

TouchControlsState Tab5Emu::touch_controls_state() const {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  return controls_state_;
}

bool Tab5Emu::touch_overlay_visible() const {
  std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
  return touch_overlay_visible_locked();
}

bool Tab5Emu::touch_overlay_visible_locked() const {
  return touch_controls_.mode != TouchControls::Mode::POINTER && !usb_gamepad_present() && !usb_keyboard_present();
}

void Tab5Emu::set_touch_sensitivity(int move_percent, int look_percent) {
  touch_move_percent_ = std::clamp(move_percent, kTouchSensitivityMin, kTouchSensitivityMax);
  touch_look_percent_ = std::clamp(look_percent, kTouchSensitivityMin, kTouchSensitivityMax);
}

// ---------------------------------------------------------------------------
// fingers
// ---------------------------------------------------------------------------

void Tab5Emu::release_fingers_locked() {
  for (auto &f : fingers_) {
    f = {};
  }
  controls_state_ = {};
  controls_pad_ = {};
}

// the button whose hit circle holds (x, y), the nearest one if several do
// (kButton + its index), or kNone
int Tab5Emu::hit_button_locked(int x, int y) const {
  const auto &c = touch_controls_;
  int best = kNone;
  float best_d2 = 0;
  for (size_t i = 0; i < c.num_buttons && i < TouchControls::MAX_BUTTONS; i++) {
    const auto &b = c.buttons[i];
    const float r = b.hit_r > 0 ? b.hit_r : b.r * kButtonHitScale;
    const float d2 = static_cast<float>((x - b.x) * (x - b.x) + (y - b.y) * (y - b.y));
    if (d2 <= r * r && (best == kNone || d2 < best_d2)) {
      best = kButton + static_cast<int>(i);
      best_d2 = d2;
    }
  }
  return best;
}

// the control a finger landing at (x, y) takes: a button (kButton + index), a
// stick (its index), the d-pad (kDpad), the menu hot corner (kMenu), or none
int Tab5Emu::hit_control_locked(int x, int y) const {
  const auto &c = touch_controls_;
  if (const int b = hit_button_locked(x, y); b != kNone) {
    return b;
  }
  if (x >= static_cast<int>(lcd_width()) - 100 && y < 100) {
    return kMenu;
  }
  const auto &dp = c.dpad;
  if (dp.present && x >= dp.x0 && x < dp.x1 && y >= dp.y0 && y < dp.y1) {
    return kDpad;
  }
  for (size_t i = 0; i < c.num_sticks && i < TouchControls::MAX_STICKS; i++) {
    const auto &s = c.sticks[i];
    if (x >= s.x0 && x < s.x1 && y >= s.y0 && y < s.y1) {
      bool held = false;
      for (const auto &f : fingers_) {
        held |= f.down && f.control == static_cast<int>(i);
      }
      if (!held) {
        return static_cast<int>(i);
      }
    }
  }
  return kNone;
}

void Tab5Emu::track_fingers_locked(const std::pair<int, int> *points, size_t n) {
  const auto &c = touch_controls_;
  auto is_face = [&](int control) {
    if (control < kButton) return false;
    const int b = c.buttons[control - kButton].gamepad_button;
    return b >= static_cast<int>(GamepadState::Button::A) && b <= static_cast<int>(GamepadState::Button::Y);
  };
  std::array<bool, kMaxFingers> taken{};
  // each finger down follows its nearest point; one with none left is lifted
  for (auto &f : fingers_) {
    if (!f.down) {
      continue;
    }
    int best = -1, best_d2 = kTrackRadius * kTrackRadius;
    for (size_t i = 0; i < n && i < kMaxFingers; i++) {
      if (taken[i]) continue;
      const int dx = points[i].first - f.x, dy = points[i].second - f.y;
      const int d2 = dx * dx + dy * dy;
      if (d2 <= best_d2) {
        best = static_cast<int>(i);
        best_d2 = d2;
      }
    }
    if (best < 0) {
      f = {};
      continue;
    }
    taken[best] = true;
    f.x = static_cast<int16_t>(points[best].first);
    f.y = static_cast<int16_t>(points[best].second);
    // a finger on a face button slides onto the next one
    if (is_face(f.control)) {
      if (const int h = hit_button_locked(f.x, f.y); is_face(h)) {
        f.control = static_cast<int8_t>(h);
      }
    }
  }
  // a new point is a new finger, on whatever control it landed
  for (size_t i = 0; i < n && i < kMaxFingers; i++) {
    if (taken[i]) continue;
    auto slot = std::find_if(fingers_.begin(), fingers_.end(), [](const Finger &f) { return !f.down; });
    if (slot == fingers_.end()) break;
    const int x = points[i].first, y = points[i].second;
    slot->down = true;
    slot->x = slot->origin_x = static_cast<int16_t>(x);
    slot->y = slot->origin_y = static_cast<int16_t>(y);
    slot->control = static_cast<int8_t>(hit_control_locked(x, y));
    if (slot->control == kMenu ||
        (slot->control >= kButton && c.buttons[slot->control - kButton].gamepad_button == TouchControls::MENU)) {
      menu_requested_ = true;
    }
  }
  // what they do
  TouchControlsState st{};
  GamepadState pad{};
  const float move_gain = touch_move_percent_.load(std::memory_order_relaxed) / 100.0f;
  for (const auto &f : fingers_) {
    if (!f.down) continue;
    if (f.control >= kButton) {
      const int i = f.control - kButton;
      st.buttons |= 1u << i;
      const int gb = c.buttons[i].gamepad_button;
      if (gb >= 0) pad.buttons |= static_cast<uint16_t>(1u << gb);
    } else if (f.control == kDpad) {
      // the directions it points to from the pad's centre (wherever it moved)
      const int dx = f.x - c.dpad.x, dy = f.y - c.dpad.y;
      const int dead = std::max(12, c.dpad.r / 4);
      if (dx > dead && std::abs(dx) > std::abs(dy) / 2) pad.right = 1;
      if (dx < -dead && std::abs(dx) > std::abs(dy) / 2) pad.left = 1;
      if (dy > dead && std::abs(dy) > std::abs(dx) / 2) pad.down = 1;
      if (dy < -dead && std::abs(dy) > std::abs(dx) / 2) pad.up = 1;
    } else if (f.control >= 0 && f.control < static_cast<int>(c.num_sticks)) {
      const auto &s = c.sticks[f.control];
      auto &ss = st.sticks[f.control];
      // a MOVE stick's travel is scaled by the move sensitivity: above 100 %
      // the knob reaches the ring (full deflection) with less of it
      const float gain = s.role == TouchControls::Stick::Role::MOVE ? move_gain : 1.0f;
      float dx = static_cast<float>(f.x - f.origin_x) * gain, dy = static_cast<float>(f.y - f.origin_y) * gain;
      const float d = std::sqrt(dx * dx + dy * dy);
      const float r = std::max<float>(1.0f, s.radius);
      if (d > r) {
        dx *= r / d;
        dy *= r / d;
      }
      ss.active = true;
      ss.x = dx / r;
      ss.y = dy / r;
      ss.origin_x = f.origin_x;
      ss.origin_y = f.origin_y;
      ss.knob_x = static_cast<int16_t>(f.origin_x + std::lround(dx));
      ss.knob_y = static_cast<int16_t>(f.origin_y + std::lround(dy));
    }
  }
  controls_state_ = st;
  controls_pad_ = pad;
}

// ---------------------------------------------------------------------------
// drawing (the video task)
// ---------------------------------------------------------------------------

// The frame's overlay items: at the screen's resolution (the side bars, and
// over the picture unless overlay_staging_) and the staging frame's. The side
// bars are drawn here when what they show changed. A virtual gamepad is laid
// out again first if the picture's width changed (the video setting).
void Tab5Emu::begin_overlay_frame(const Layout &lo) {
  overlay_items_count_ = 0;
  screen_items_count_ = 0;
  constexpr int W = static_cast<int>(lcd_width());
  const int box_x0 = lo.box_x0, box_y0 = lo.box_y0;
  overlay_box_x0_ = box_x0;
  overlay_box_y0_ = box_y0;
  overlay_box_x1_ = box_x0 + static_cast<int>(lo.out_w);
  overlay_box_y1_ = box_y0 + static_cast<int>(lo.out_h);
  TouchControls c;
  TouchControlsState st;
  GamepadState pad;
  uint32_t version;
  bool visible;
  {
    std::lock_guard<std::mutex> lk(touch_gamepad_.mutex);
    if (touch_pad_layout_ && display_width_ != touch_layout_width_) {
      touch_controls_ = make_gamepad_layout(touch_pad_spec_, display_width_, touch_controls_.mode);
      touch_layout_width_ = display_width_;
      touch_controls_version_++;
      release_fingers_locked();
    }
    visible = touch_overlay_visible_locked();
    c = touch_controls_;
    st = controls_state_;
    pad = controls_pad_;
    version = touch_controls_version_;
  }
  const float sx = std::max(0.25f, lo.scale_x), sy = std::max(0.25f, lo.scale_y);
  // full resolution compositing needs the panel's rows to be the picture's
  // columns (it is portrait: 90 / 270)
  // (and a 16 x 16 staging pixel cell must fit the cell buffer), while the
  // video task keeps up with it (overlay_keeps_up)
  const size_t cell16 = static_cast<size_t>(std::ceil(16 * sx)) * static_cast<size_t>(std::ceil(16 * sy)) * 2;
  overlay_staging_ = std::max(sx, sy) < kStagingMaxScale || !lo.swap || cell16 > kOverlayCellBytes ||
                     (visible && !overlay_keeps_up(version, sx, sy, box_x0));
  if (visible) {
    if (version != overlay_built_version_ || sx != overlay_built_sx_ || sy != overlay_built_sy_ ||
        overlay_staging_ != overlay_built_staging_) {
      build_overlay_masks(c, sx, sy, overlay_staging_);
      overlay_built_version_ = version;
      overlay_built_sx_ = sx;
      overlay_built_sy_ = sy;
      overlay_built_staging_ = overlay_staging_;
    }
    // one mask of a control, centred on (cx, cy) (+ dx, dy pixels)
    auto push = [&](const ControlMasks &cm, int16_t MaskSet::*which, int cx, int cy, uint16_t color, uint8_t opacity,
                    int dx = 0, int dy = 0) {
      const int16_t ms = cm.screen.*which;
      if (ms >= 0 && screen_items_count_ < screen_items_.size()) {
        const auto &m = overlay_masks_[ms];
        screen_items_[screen_items_count_++] = {ms, static_cast<int16_t>(cx - m.w / 2 + dx),
                                                static_cast<int16_t>(cy - m.h / 2 + dy), color, opacity};
      }
      const int16_t mt = cm.staging.*which;
      if (overlay_staging_ && mt >= 0 && overlay_items_count_ < overlay_items_.size()) {
        const auto &m = overlay_masks_[mt];
        const int x = static_cast<int>(std::lround((cx - box_x0) / sx)) - m.w / 2 + dx;
        const int y = static_cast<int>(std::lround((cy - box_y0) / sy)) - m.h / 2 + dy;
        overlay_items_[overlay_items_count_++] = {mt, static_cast<int16_t>(x), static_cast<int16_t>(y), color,
                                                  opacity};
      }
    };
    auto push_arrow = [&](const ControlMasks &cm, int k, int cx, int cy, uint16_t color, uint8_t opacity, int dx = 0,
                          int dy = 0) {
      ControlMasks one{};
      one.screen.label = cm.screen.arrow[k];
      one.staging.label = cm.staging.arrow[k];
      push(one, &MaskSet::label, cx, cy, color, opacity, dx, dy);
    };
    constexpr uint16_t white = 0xFFFF, black = 0x0000;
    for (size_t i = 0; i < c.num_buttons && i < TouchControls::MAX_BUTTONS; i++) {
      const auto &b = c.buttons[i];
      const auto &cm = button_masks_[i];
      const bool held = st.buttons & (1u << i);
      push(cm, &MaskSet::shadow, b.x, b.y, black, 70);
      if (held) push(cm, &MaskSet::fill, b.x, b.y, white, 70);
      push(cm, &MaskSet::ring, b.x, b.y, white, held ? 230 : 140);
      push(cm, &MaskSet::label, b.x, b.y, black, 150, 1, 1);
      push(cm, &MaskSet::label, b.x, b.y, white, held ? 255 : 200);
    }
    for (size_t i = 0; i < c.num_sticks && i < TouchControls::MAX_STICKS; i++) {
      const auto &s = c.sticks[i];
      const auto &cm = stick_masks_[i];
      const auto &ss = st.sticks[i];
      const int bx = ss.active ? ss.origin_x : s.rest_x, by = ss.active ? ss.origin_y : s.rest_y;
      push(cm, &MaskSet::shadow, bx, by, black, ss.active ? 70 : 45);
      push(cm, &MaskSet::ring, bx, by, white, ss.active ? 150 : 90);
      if (ss.active) {
        push(cm, &MaskSet::fill, ss.knob_x, ss.knob_y, white, 80);
        push(cm, &MaskSet::knob_ring, ss.knob_x, ss.knob_y, white, 200);
      } else {
        push(cm, &MaskSet::label, bx, by, black, 110, 1, 1);
        push(cm, &MaskSet::label, bx, by, white, 150);
      }
    }
    if (c.dpad.present) {
      const auto &cm = dpad_masks_;
      const auto &d = c.dpad;
      push(cm, &MaskSet::shadow, d.x, d.y, black, 70);
      push(cm, &MaskSet::ring, d.x, d.y, white, 140);
      const int off = d.r * 62 / 100;
      const int ax[4] = {d.x, d.x, d.x - off, d.x + off}, ay[4] = {d.y - off, d.y + off, d.y, d.y};
      const bool held[4] = {pad.up != 0, pad.down != 0, pad.left != 0, pad.right != 0};
      for (int k = 0; k < 4; k++) {
        if (held[k]) push(cm, &MaskSet::fill, ax[k], ay[k], white, 80);
        push_arrow(cm, k, ax[k], ay[k], black, 150, 1, 1);
        push_arrow(cm, k, ax[k], ay[k], white, held[k] ? 255 : 190);
      }
    }
  }
  if (!lo.swap) {
    return; // (the side bars are drawn as whole panel rows)
  }
  // each side bar is drawn again when what it shows changed (or the screen
  // was cleared)
  const bool dirty = bars_dirty_.exchange(false);
  for (int side = 0; side < 2; side++) {
    const int x0 = side ? std::min(W, overlay_box_x1_) : 0, x1 = side ? W : std::max(0, box_x0);
    uint32_t hash = 2166136261u ^ static_cast<uint32_t>(x0) ^ (static_cast<uint32_t>(x1) << 16);
    for (size_t k = 0; k < screen_items_count_; k++) {
      const auto &it = screen_items_[k];
      if (it.x >= x1 || it.x + overlay_masks_[it.mask].w <= x0) continue;
      for (uint32_t v : {static_cast<uint32_t>(it.mask), static_cast<uint32_t>(static_cast<uint16_t>(it.x)),
                         static_cast<uint32_t>(static_cast<uint16_t>(it.y)), static_cast<uint32_t>(it.color),
                         static_cast<uint32_t>(it.opacity)}) {
        hash = (hash ^ v) * 16777619u;
      }
    }
    if (x1 > x0 && (dirty || hash != bars_hash_[side])) {
      draw_bar(lo, x0, x1);
    }
    bars_hash_[side] = hash;
  }
}

// Blend `count` items into an image, each pixel by blend(pixel, item, alpha),
// clipped to [x0, x1) x [y0, y1): at(x, y) is the pixel (x, y), and the pixel (x + 1, y) is `step` pixels
// from it; a run whose pixels are not all in [lo, hi) is skipped (the clip
// keeps them there: this only guards the buffer's neighbours).
template <typename Pixel, typename At, typename Blend>
static void blend_items(const std::vector<Tab5Emu::OverlayMask> &masks, const Tab5Emu::OverlayItem *items,
                        size_t count, int x0, int y0, int x1, int y1, At &&at, ptrdiff_t step, const Pixel *lo,
                        const Pixel *hi, Blend &&blend) {
  for (size_t k = 0; k < count; k++) {
    const auto &it = items[k];
    const auto &m = masks[it.mask];
    if (it.x >= x1 || it.x + m.w <= x0 || it.y >= y1 || it.y + m.h <= y0) continue;
    // the runs are in row order: from the first in the clip's rows to the last
    const int dy0 = y0 - it.y, dy1 = y1 - it.y;
    auto first = std::lower_bound(m.runs.begin(), m.runs.end(), dy0,
                                  [](const Tab5Emu::OverlayMask::Run &r, int dy) { return r.dy < dy; });
    for (auto run_it = first; run_it != m.runs.end() && run_it->dy < dy1; ++run_it) {
      const auto &run = *run_it;
      const int y = it.y + run.dy;
      int xa = it.x + run.dx;
      const int skip = std::max(0, x0 - xa);
      xa += skip;
      const int xb = std::min(it.x + run.dx + static_cast<int>(run.len), x1);
      if (xb <= xa) continue;
      Pixel *d = at(xa, y);
      const Pixel *last = d + step * (xb - xa - 1);
      if (d < lo || d >= hi || last < lo || last >= hi) continue;
      const uint8_t *alpha = m.alpha.data() + run.alpha_at + skip;
      for (int x = xa; x < xb; x++, alpha++, d += step) {
        blend(*d, it, *alpha);
      }
    }
  }
}

// an item over a pixel of the picture
static inline void over_rgb565(uint16_t &d, const Tab5Emu::OverlayItem &it, uint8_t alpha) {
  constexpr uint32_t kSpread = 0x07E0F81F; // RGB565 as G in the top half, R and B in the bottom one
  const uint32_t a5 = (alpha * it.opacity + 1023u) >> 11; // 0 .. 32
  if (!a5) return;
  const uint32_t s32 = (it.color | (static_cast<uint32_t>(it.color) << 16)) & kSpread;
  const uint32_t d32 = (d | (static_cast<uint32_t>(d) << 16)) & kSpread;
  const uint32_t r32 = ((((s32 - d32) * a5) >> 5) + d32) & kSpread;
  d = static_cast<uint16_t>(r32 | (r32 >> 16));
}

// an item over a pixel of the overlay's own picture (ARGB8888, not
// premultiplied), so that the result over any picture is what the items one
// after the other would have made of it
static inline void over_argb8888(uint32_t &d, const Tab5Emu::OverlayItem &it, uint8_t alpha) {
  const uint32_t a = (alpha * it.opacity + 127u) / 255;
  if (!a) return;
  const uint32_t under = (d >> 24) * (255 - a);     // the alpha that stays of what is there, x 255
  const uint32_t total = a * 255 + under;           // the new alpha, x 255
  const uint32_t r = (it.color >> 11) * 255u / 31, g = ((it.color >> 5) & 63) * 255u / 63, b = (it.color & 31) * 255u / 31;
  auto mix = [&](uint32_t s, uint32_t was) { return (s * a * 255 + was * under + total / 2) / total; };
  d = (total + 127) / 255 << 24 | mix(r, (d >> 16) & 255) << 16 | mix(g, (d >> 8) & 255) << 8 | mix(b, d & 255);
}

// blend the overlay over the picture into the tile buffer (RGB565, tw x th,
// pitch tw) that holds the staging rect at (x0, y0)
void Tab5Emu::blend_overlay_tile(uint16_t *tile, int x0, int y0, int tw, int th) {
  blend_items(
      overlay_masks_, overlay_items_.data(), overlay_items_count_, x0, y0, x0 + tw, y0 + th,
      [=](int x, int y) { return tile + (y - y0) * tw + (x - x0); }, 1, tile, tile + tw * th, over_rgb565);
}

// the panel pixel of landscape pixel (x, y), as the PPA rotates the picture:
// 90: (y, W - 1 - x); 270: (H - 1 - y, x) (column, row)
static inline void landscape_to_panel(bool cw, int x, int y, int &col, int &row) {
  constexpr int W = static_cast<int>(Tab5Emu::lcd_width()), H = static_cast<int>(Tab5Emu::lcd_height());
  row = cw ? W - 1 - x : x;
  col = cw ? y : H - 1 - y;
}

// Draw the side bar [x0, x1) (landscape columns: the picture never covers
// them) with its controls, kBarStrip columns at a time: each strip is
// composed in the cell buffer (cleared, the controls blended in) and copied
// to the frame buffer whole, so the panel never shows it half drawn. The
// panel is portrait (90 / 270): a landscape column is a panel row.
void Tab5Emu::draw_bar(const Layout &lo, int x0, int x1) {
  auto *fb = static_cast<uint16_t *>(dpi_frame_buffer());
  if (!fb || !cell_buf_) {
    return;
  }
  constexpr int W = static_cast<int>(lcd_width()), H = static_cast<int>(lcd_height());
  const int pw = static_cast<int>(Bsp::display_width()); // a panel row's pixels (= H)
  const bool cw = lo.angle == PPA_SRM_ROTATION_ANGLE_90;
  const int strip = std::min<int>(kBarStrip, static_cast<int>(kOverlayCellBytes / (sizeof(uint16_t) * pw)));
  for (int xs = x0; xs < x1; xs += strip) {
    const int n = std::min(strip, x1 - xs);
    // the panel rows of landscape columns [xs, xs + n)
    const int row0 = cw ? W - xs - n : xs;
    memset(cell_buf_, 0, static_cast<size_t>(n) * pw * sizeof(uint16_t));
    blend_items(
        overlay_masks_, screen_items_.data(), screen_items_count_, xs, 0, xs + n, H,
        [&](int x, int y) {
          int col, row;
          landscape_to_panel(cw, x, y, col, row);
          return cell_buf_ + (row - row0) * pw + col;
        },
        cw ? -pw : pw, cell_buf_, cell_buf_ + n * pw, over_rgb565);
    uint16_t *dst = fb + static_cast<size_t>(row0) * pw;
    const size_t bytes = static_cast<size_t>(n) * pw * sizeof(uint16_t);
    memcpy(dst, cell_buf_, bytes);
    esp_cache_msync(dst, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
  }
}

// Whether the overlay at the screen's resolution leaves the video task time
// for every frame: measured over windows of frames while it is drawn so for
// the layout (the controls, the picture's scale and place); after two windows
// in a row with frames dropped, the layout's overlay is blended in at the
// staging frame's resolution instead (cheap), until the layout changes.
bool Tab5Emu::overlay_keeps_up(uint32_t version, float sx, float sy, int box_x0) {
  constexpr uint32_t kWarmup = 120, kWindow = 120;
  constexpr float kMaxDropped = 0.08f;
  auto &k = overlay_cost_;
  const uint32_t shown = frames_blitted_.load(std::memory_order_relaxed);
  const uint32_t dropped = frames_dropped_.load(std::memory_order_relaxed);
  if (version != k.version || sx != k.sx || sy != k.sy || box_x0 != k.box_x0) {
    k = {.version = version, .sx = sx, .sy = sy, .box_x0 = box_x0, .full_res = true, .bad_windows = 0,
         .since_shown = shown + kWarmup, .since_dropped = dropped};
    return true;
  }
  if (!k.full_res) {
    return false;
  }
  if (shown < k.since_shown) {
    k.since_dropped = dropped; // (still warming up)
    return true;
  }
  if (shown - k.since_shown >= kWindow) {
    const uint32_t d = dropped - k.since_dropped, n = shown - k.since_shown + d;
    k.bad_windows = d > kMaxDropped * n ? k.bad_windows + 1 : 0;
    if (k.bad_windows >= 2) {
      k.full_res = false;
      logger_.info("touch overlay: {} of {} frames dropped at the screen's resolution; blending it in before the "
                   "scaling instead",
                   d, n);
      return false;
    }
    k.since_shown = shown;
    k.since_dropped = dropped;
  }
  return true;
}

bool Tab5Emu::overlay_covers(int x0, int y0, int x1, int y1) const {
  for (size_t k = 0; k < screen_items_count_; k++) {
    const auto &it = screen_items_[k];
    const auto &m = overlay_masks_[it.mask];
    if (it.x < x1 && it.x + m.w > x0 && it.y < y1 && it.y + m.h > y0) {
      return true;
    }
  }
  return false;
}

void Tab5Emu::blend_overlay_cell(const Layout &lo, uint16_t *cell, const PanelRect &r) {
  const bool cw = lo.angle == PPA_SRM_ROTATION_ANGLE_90;
  const int col0 = static_cast<int>(r.col), row0 = static_cast<int>(r.row);
  const int cols = static_cast<int>(r.cols), rows = static_cast<int>(r.rows);
  blend_items(
      overlay_masks_, screen_items_.data(), screen_items_count_, r.x0, r.y0, r.x1, r.y1,
      [&](int x, int y) {
        int col, row;
        landscape_to_panel(cw, x, y, col, row);
        return cell + (row - row0) * cols + (col - col0);
      },
      cw ? -cols : cols, cell, cell + rows * cols, over_rgb565);
}

const uint32_t *Tab5Emu::overlay_argb(const Layout &lo, const PanelRect &r) {
  if (!ppa_blend_client_) {
    return nullptr;
  }
  if (!overlay_argb_ && !overlay_argb_tried_) {
    overlay_argb_tried_ = true; // (once a game; leaving it some)
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > kOverlayArgbBytes + 1024 * 1024) {
      overlay_argb_ = static_cast<uint8_t *>(
          heap_caps_aligned_alloc(128, kOverlayArgbBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!overlay_argb_) {
      logger_.info("no {} KB of PSRAM for the touch controls' picture: the CPU blends them in", kOverlayArgbBytes / 1024);
    }
  }
  const size_t count = static_cast<size_t>(r.cols) * r.rows, bytes = (count * sizeof(uint32_t) + 127) & ~size_t(127);
  if (!overlay_argb_ || overlay_rects_used_ >= overlay_rects_.size() || overlay_argb_used_ + bytes > kOverlayArgbBytes) {
    return nullptr;
  }
  auto &rect = overlay_rects_[overlay_rects_used_++];
  const uint32_t offset = overlay_argb_used_;
  overlay_argb_used_ += bytes;
  // what is in it (FNV-1a over the items it has)
  uint32_t key = 2166136261u;
  auto add = [&](uint32_t v) { key = (key ^ v) * 16777619u; };
  add(overlay_built_version_);
  add(static_cast<uint32_t>(lo.angle));
  for (int v : {r.x0, r.y0, r.x1, r.y1}) add(static_cast<uint32_t>(v));
  for (size_t k = 0; k < screen_items_count_; k++) {
    const auto &it = screen_items_[k];
    const auto &m = overlay_masks_[it.mask];
    if (it.x < r.x1 && it.x + m.w > r.x0 && it.y < r.y1 && it.y + m.h > r.y0) {
      add(static_cast<uint32_t>(it.mask) << 16 | it.color);
      add(static_cast<uint32_t>(static_cast<uint16_t>(it.x)) << 16 | static_cast<uint16_t>(it.y));
      add(it.opacity);
    }
  }
  auto *picture = reinterpret_cast<uint32_t *>(overlay_argb_ + offset);
  if (rect.key == key && rect.offset == offset) {
    return picture;
  }
  rect = {key, offset};
  memset(picture, 0, bytes);
  const bool cw = lo.angle == PPA_SRM_ROTATION_ANGLE_90;
  const int col0 = static_cast<int>(r.col), row0 = static_cast<int>(r.row), cols = static_cast<int>(r.cols);
  blend_items(
      overlay_masks_, screen_items_.data(), screen_items_count_, r.x0, r.y0, r.x1, r.y1,
      [&](int x, int y) {
        int col, row;
        landscape_to_panel(cw, x, y, col, row);
        return picture + (row - row0) * cols + (col - col0);
      },
      cw ? -cols : cols, picture, picture + count, over_argb8888);
  esp_cache_msync(picture, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
  return picture;
}
