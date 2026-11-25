#pragma once
// Host input from a DualSense (PS5) controller over USB or Bluetooth: buttons, sticks, triggers,
// touch pad and motion sensors, read as HID input reports on a thread of its own, and rumble /
// light bar written back. Windows only for now (hid.dll + SetupAPI); elsewhere nothing is found.
//
// Report layout (facts of the controller's HID reports; offsets after the report ID byte):
//   USB input report 0x01 (64 bytes); Bluetooth input report 0x31 has one more byte first.
//   [0] LX [1] LY [2] RX [3] RY [4] L2 [5] R2 (0..255, y grows downwards) [6] sequence
//   [7] D-pad hat in [3:0] (0 up, clockwise to 7 up-left, 8 none), Square b4, Cross b5,
//       Circle b6, Triangle b7
//   [8] L1 b0, R1 b1, L2 b2, R2 b3, Create b4, Options b5, L3 b6, R3 b7
//   [9] PS b0, touch-pad click b1, mute b2
//   [15..20] gyroscope pitch, yaw, roll; [21..26] accelerometer x, y, z (int16 little endian)
//   [27..30] sensor timestamp (units of 1/3 microsecond)
//   [32..39] two touch points of 4 bytes: byte 0 bit 7 set = not touching, bits 6:0 the
//       contact id; x = byte 1 | (byte 2 & 0x0F) << 8, y = byte 2 >> 4 | byte 3 << 4 (the pad
//       is 1920 x 1080)
//   Feature report 0x05 (41 bytes): calibration, int16 little endian from byte 1: gyro bias
//   pitch, yaw, roll; gyro pitch+, pitch-, yaw+, yaw-, roll+, roll-; gyro speed+, speed-;
//   accelerometer x+, x-, y+, y-, z+, z-.
//   USB output report 0x02 (48 bytes): [1] 0x03 = rumble valid, [2] 0x04 = light bar valid,
//   [3] right (small) motor, [4] left (large) motor, [45..47] light bar red, green, blue.

#include <cstddef>
#include <cstdint>

#include "ps4/libScePad.h"

namespace ps4::padinput {

/// Sensor calibration (feature report 0x05). `valid` false: nominal scales are used.
struct DualSenseCalibration {
    bool valid = false;
    int16_t gyro_bias[3] = {};
    int16_t gyro_plus[3] = {}, gyro_minus[3] = {};
    int16_t gyro_speed_plus = 0, gyro_speed_minus = 0;
    int16_t accel_plus[3] = {}, accel_minus[3] = {};
};

/// Reads the calibration from feature report 0x05 (`report[0]` is its ID). False when it
/// is too short or degenerate.
bool parse_dualsense_calibration(const uint8_t* report, std::size_t n, DualSenseCalibration* out);

/// Decodes an input report (`report[0]` is its ID: 0x01 over USB, 0x31 over Bluetooth) into
/// a pad state with motion (acceleration in g, angular velocity in rad/s about x, y, z) and
/// touches (scaled to the DualShock 4's 1920 x 943). False for other reports.
bool parse_dualsense_input(const uint8_t* report, std::size_t n, const DualSenseCalibration& cal,
                           ps4::libScePad::HostPadState* out);

/// The connected DualSense's latest state; false when none is connected (it is looked for
/// again every two seconds).
bool read_dualsense(ps4::libScePad::HostPadState* out);

/// Rumble (0..255 each) and light bar colour of the connected DualSense, if any.
void set_dualsense_output(uint8_t large, uint8_t small, uint8_t red, uint8_t green, uint8_t blue);

}  // namespace ps4::padinput
