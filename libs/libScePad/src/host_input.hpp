#pragma once
// Host input for the title's controller: a DualSense (dualsense.hpp), else an XInput game
// controller, else the keyboard.
//
// XInput (xinput1_4.dll, loaded at run time) maps onto the DualShock 4 like this:
//   A Cross, B Circle, X Square, Y Triangle, LB L1, RB R1, LT L2, RT R2 (analog and a button
//   past 1/8 travel), LS L3, RS R3, Start Options, Back touch-pad click, D-pad, both sticks.
// Keyboard (read only while a window of this process has focus):
//   arrows D-pad, W/A/S/D left stick, I/J/K/L right stick, Enter or Space Cross,
//   Escape or Backspace Circle, F Square, R Triangle, Q L1, E R1, 1 L2, 3 R2, Z L3, C R3,
//   Tab Options, T touch-pad click.
// With PS4RL_HEADLESS=1 nothing is read: the pad is connected and idle.

#include <cstdint>

#include "ps4/libScePad.h"

namespace ps4::padinput {

using HostPad = ps4::libScePad::HostPadState;

/// The current state of a DualSense, else the first XInput controller, else the keyboard.
HostPad read_host_pad();

/// Sets the first XInput controller's rumble: large (low-frequency) and small (high-frequency)
/// motor, 0..255. No effect without a controller or headless.
void set_host_vibration(uint8_t large, uint8_t small);

/// Maps an XInput state to a pad (exposed for tests): wButtons, triggers 0..255,
/// thumbs -32768..32767 with y growing upwards.
HostPad from_xinput(uint16_t buttons, uint8_t left_trigger, uint8_t right_trigger, int16_t lx, int16_t ly, int16_t rx,
                    int16_t ry);

}  // namespace ps4::padinput
