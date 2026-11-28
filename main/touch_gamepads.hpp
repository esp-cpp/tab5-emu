#pragma once

#include "lvgl.h"

#include "rom_info.hpp"
#include "touch_controls.hpp"

/// Each console's touch virtual gamepad: the buttons its core reads (see the
/// cores' input code for which GamepadState button is which), named as on the
/// console's own pad. Games with their own touch controls (Jedi Knight) or
/// none (ScummVM) set them after the cart has set this.
inline VirtualGamepad touch_gamepad_for(Emulator platform) {
  using B = GamepadState::Button;
  using S = VirtualGamepad::FaceStyle;
  VirtualGamepad p{};
  switch (platform) {
  case Emulator::NES:
  case Emulator::GAMEBOY:
  case Emulator::GAMEBOY_COLOR:
    // (X toggles the core's frame limiter: not on the pad)
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::B, "B"}, {B::A, "A"}}};
    break;
  case Emulator::GBA:
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::B, "B"}, {B::A, "A"}}};
    p.l = "L";
    p.r = "R";
    break;
  case Emulator::SNES:
    p.l = "L";
    p.r = "R";
    break;
  case Emulator::SEGA_MASTER_SYSTEM:
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::B, "1"}, {B::A, "2"}}};
    p.start = nullptr;
    p.select = "PAUSE";
    break;
  case Emulator::SEGA_GAME_GEAR:
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::B, "1"}, {B::A, "2"}}};
    p.select = nullptr;
    break;
  case Emulator::SEGA_GENESIS:
  case Emulator::SEGA_MEGA_DRIVE:
    // A B C, left to right
    p.style = S::ROW;
    p.num_face = 3;
    p.face = {{{B::B, "A"}, {B::A, "B"}, {B::Y, "C"}}};
    p.select = nullptr;
    break;
  case Emulator::MSX:
    // A / B: fire (space / enter); Y: fMSX's menu; Start: F1; Select: the
    // on-screen keyboard
    p.num_face = 3;
    p.face = {{{B::A, "A"}, {B::B, "B"}, {B::Y, LV_SYMBOL_LIST}}};
    p.start = "F1";
    p.select = LV_SYMBOL_KEYBOARD;
    break;
  case Emulator::PICO8:
    p.style = S::PAIR;
    p.num_face = 2;
    p.face = {{{B::A, "O"}, {B::B, "X"}}};
    p.start = "PAUSE";
    p.select = nullptr;
    break;
  case Emulator::DOOM:
    p.face = {{{B::A, "FIRE"}, {B::B, "RUN"}, {B::X, "USE"}, {B::Y, "WPN"}}};
    p.start = "MENU";
    p.select = "MAP";
    break;
  case Emulator::DARK_FORCES:
    p.select = "ALT"; // the modifier: with it held the buttons do their second job
    break;
  case Emulator::MGS:
  case Emulator::TPM:
    p.face = {{{B::A, "#circle"}, {B::B, "#cross"}, {B::X, "#triangle"}, {B::Y, "#square"}}};
    p.l = "L1";
    p.r = "R1";
    p.l2 = "L2";
    p.r2 = "R2";
    break;
  default:
    break;
  }
  return p;
}
