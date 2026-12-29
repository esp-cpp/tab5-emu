#pragma once

#include "lvgl.h"

#include "rom_info.hpp"
#include "touch_controls.hpp"

/// Each console's touch virtual gamepad (of the PC's games, some cores' own):
/// the buttons its core reads (see the cores' input code for which
/// GamepadState button is which), named as on the console's own pad. Games
/// with their own touch controls (Jedi Knight) or none (ScummVM) set them
/// after the cart has set this.
inline VirtualGamepad touch_gamepad_for(const Platform &platform) {
  using B = GamepadState::Button;
  using S = VirtualGamepad::FaceStyle;
  VirtualGamepad p{};
  const Console console = console_of(platform);
  const std::string &key = console_info(console).key, &core = platform.core();
  if (key == "nes" || key == "gb" || key == "gbc") {
    // (X toggles the core's frame limiter: not on the pad)
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::B, "B"}, {B::A, "A"}}};
  } else if (key == "gba") {
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::B, "B"}, {B::A, "A"}}};
    p.l = "L";
    p.r = "R";
  } else if (key == "snes") {
    p.l = "L";
    p.r = "R";
  } else if (key == "sms") {
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::B, "1"}, {B::A, "2"}}};
    p.start = nullptr;
    p.select = "PAUSE";
  } else if (key == "gg") {
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::B, "1"}, {B::A, "2"}}};
    p.select = nullptr;
  } else if (key == "genesis") {
    // A B C, left to right
    p.style = S::ROW;
    p.num_face = 3;
    p.face = {{{B::B, "A"}, {B::A, "B"}, {B::Y, "C"}}};
    p.select = nullptr;
  } else if (key == "msx") {
    // A / B: fire (space / enter); Y: fMSX's menu; Start: F1; Select: the
    // on-screen keyboard
    p.num_face = 3;
    p.face = {{{B::A, "A"}, {B::B, "B"}, {B::Y, LV_SYMBOL_LIST}}};
    p.start = "F1";
    p.select = LV_SYMBOL_KEYBOARD;
  } else if (key == "pico8") {
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::A, "O"}, {B::B, "X"}}};
    p.start = "PAUSE";
    p.select = nullptr;
  } else if (key == "playstation") {
    p.face = {{{B::A, "#circle"}, {B::B, "#cross"}, {B::X, "#triangle"}, {B::Y, "#square"}}};
    p.l = "L1";
    p.r = "R1";
    p.l2 = "L2";
    p.r2 = "R2";
  } else if (core == "doom") {
    p.face = {{{B::A, "FIRE"}, {B::B, "RUN"}, {B::X, "USE"}, {B::Y, "WPN"}}};
    p.start = "MENU";
    p.select = "MAP";
  } else if (core == "darkforces") {
    p.select = "ALT"; // the modifier: with it held the buttons do their second job
  }
  return p;
}
