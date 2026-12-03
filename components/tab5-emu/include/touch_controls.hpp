#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "emu_gamepad_state.hpp"

/// A game's touch controls: sticks, buttons and a d-pad. A game sets its own
/// (Tab5Emu::set_touch_controls()) or has Tab5Emu lay out a virtual gamepad
/// for it (Tab5Emu::set_touch_gamepad()). They are drawn while no USB gamepad
/// or keyboard is connected (Tab5Emu::touch_overlay_visible()). Coordinates
/// are the landscape screen's (1280 x 720).
///
/// A label is UTF-8 text in LVGL's built-in fonts (LV_SYMBOL_* included), or
/// a shape: "#circle", "#cross", "#triangle" or "#square".
struct TouchControls {
  enum class Mode : uint8_t {
    GAMEPAD, ///< a virtual gamepad (Tab5Emu::set_touch_gamepad()): its buttons are touch_gamepad_state()'s
    CUSTOM,  ///< the game's own sticks and buttons, read with touch_controls_state()
    POINTER, ///< no controls: touch is only a pointer (point-and-click games, menus)
  };

  /// A virtual joystick: a finger that lands in its region becomes the stick,
  /// centred where it landed (a floating stick)
  struct Stick {
    int16_t x0{0}, y0{0}, x1{0}, y1{0}; ///< the region a finger starts the stick in
    int16_t radius{100};                ///< the knob's travel: full deflection this far out
    const char *label{nullptr};         ///< drawn at the region's resting spot while idle
    int16_t rest_x{0}, rest_y{0};       ///< where the idle stick is drawn
    /// MOVE: the deflection is scaled by the player's move sensitivity
    /// (Tab5Emu::set_touch_sensitivity(); full deflection with less travel
    /// above 100 %). LOOK: not scaled (the game scales its turning by the
    /// look sensitivity).
    enum class Role : uint8_t { OTHER, MOVE, LOOK };
    Role role{Role::OTHER};
  };

  /// Button::gamepad_button of a button that opens the pause menu
  static constexpr int8_t MENU = -2;

  /// A round button
  struct Button {
    int16_t x{0}, y{0}; ///< centre
    int16_t r{50};      ///< radius
    const char *label{nullptr};
    /// the GamepadState::Button it holds (touch_gamepad_state()); -1: none, MENU: the pause menu
    int8_t gamepad_button{-1};
    int16_t hit_r{0}; ///< a finger this close takes it (the nearest button wins); 0: r * 1.15
  };

  /// A d-pad: a finger that lands in its zone holds the directions it points
  /// to from the pad's centre (8-way, as the virtual gamepad's zone did)
  struct Dpad {
    bool present{false};
    int16_t x{0}, y{0}, r{0};             ///< drawn here
    int16_t x0{0}, y0{0}, x1{0}, y1{0};   ///< the zone a finger starts it in
  };

  static constexpr size_t MAX_STICKS = 2;
  static constexpr size_t MAX_BUTTONS = 16;

  Mode mode{Mode::GAMEPAD};
  Dpad dpad{};
  size_t num_sticks{0};
  std::array<Stick, MAX_STICKS> sticks{};
  size_t num_buttons{0};
  std::array<Button, MAX_BUTTONS> buttons{};
};

/// What the fingers on a CUSTOM layout are doing (Tab5Emu::touch_controls_state())
struct TouchControlsState {
  struct Stick {
    bool active{false};      ///< a finger holds it
    float x{0.0f}, y{0.0f};  ///< deflection in the unit circle (+x right, +y down)
    int16_t origin_x{0}, origin_y{0}; ///< where the finger landed
    int16_t knob_x{0}, knob_y{0};     ///< the knob (the finger, clamped to the radius)
  };
  std::array<Stick, TouchControls::MAX_STICKS> sticks{};
  uint32_t buttons{0}; ///< bit i: button i is held
};

/// A game's virtual gamepad: the buttons its core reads, with their names on
/// that console (Tab5Emu::set_touch_gamepad()). Tab5Emu lays it out around the
/// game's picture: in the side bars when they are wide enough, else over the
/// picture. The default is the generic pad (A / B / X / Y, Start / Select).
struct VirtualGamepad {
  enum class FaceStyle : uint8_t {
    PAIR,    ///< two: face[0] lower left, face[1] upper right (A / B pads)
    ROW,     ///< up to three, left to right (Genesis)
    DIAMOND, ///< four: face[0] right, face[1] bottom, face[2] top, face[3] left
  };
  struct Face {
    GamepadState::Button button{GamepadState::Button::A};
    const char *label{"A"};
  };
  FaceStyle style{FaceStyle::DIAMOND};
  size_t num_face{4};
  std::array<Face, 4> face{{{GamepadState::Button::A, "A"},
                            {GamepadState::Button::B, "B"},
                            {GamepadState::Button::X, "X"},
                            {GamepadState::Button::Y, "Y"}}};
  const char *l{nullptr}, *r{nullptr};   ///< the shoulders' labels (L / R); nullptr: none
  const char *l2{nullptr}, *r2{nullptr}; ///< the triggers' (L2 / R2)
  const char *start{"START"};            ///< nullptr: the game has none
  const char *select{"SELECT"};
};
