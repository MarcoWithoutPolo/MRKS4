#pragma once
// libScePad — clean-room native replacement (controller input).

#include <cstdint>
#include <string>
#include <vector>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libScePad {

// SCE_PAD_ERROR_* values.
inline constexpr int32_t kErrorInvalidHandle = static_cast<int32_t>(0x80920003u);
inline constexpr int32_t kErrorAlreadyOpened = static_cast<int32_t>(0x80920004u);
inline constexpr int32_t kErrorNotInitialized = static_cast<int32_t>(0x80920005u);
inline constexpr int32_t kPortTypeStandard = 0;  // SCE_PAD_PORT_TYPE_STANDARD

/// Initializes the library (calling it again is harmless).
PS4_API int32_t scePadInit();
/// Opens the standard controller port of the logged-in user (index 0, NULL param) and returns
/// its handle (> 0). kErrorNotInitialized before scePadInit, kErrorAlreadyOpened for a port
/// that is open. Other users, port types, indexes or a param throw: not modelled.
PS4_API int32_t scePadOpen(int32_t user_id, int32_t type, int32_t index, const void* param);
/// The handle of the port scePadOpen opened for these arguments. kErrorNotInitialized before
/// scePadInit; kErrorInvalidHandle while that port is not open (no code is documented for that
/// case; God of War only checks for a negative result). Other arguments throw like scePadOpen.
PS4_API int32_t scePadGetHandle(int32_t user_id, int32_t type, int32_t index);
/// Closes a port. kErrorInvalidHandle for anything but an open port's handle.
PS4_API int32_t scePadClose(int32_t handle);

/// ScePadLightBarParam / colour of the DualShock 4 light bar: red, green, blue, reserved.
struct PadColor {
    uint8_t r, g, b, reserved;
};
/// Sets the port's light bar colour. Host controllers have no light bar; the colour is kept
/// with the port (pad_light_bar) for a backend that has one. kErrorInvalidHandle; NULL throws.
PS4_API int32_t scePadSetLightBar(int32_t handle, const PadColor* color);
/// The port's light bar colour (all zero before it is set or for a closed port).
PS4_API PadColor pad_light_bar(int32_t handle);

// SCE_PAD_BUTTON_* bits.
inline constexpr uint32_t kButtonL3 = 0x0002, kButtonR3 = 0x0004, kButtonOptions = 0x0008, kButtonUp = 0x0010,
                          kButtonRight = 0x0020, kButtonDown = 0x0040, kButtonLeft = 0x0080, kButtonL2 = 0x0100,
                          kButtonR2 = 0x0200, kButtonL1 = 0x0400, kButtonR1 = 0x0800, kButtonTriangle = 0x1000,
                          kButtonCircle = 0x2000, kButtonCross = 0x4000, kButtonSquare = 0x8000,
                          kButtonTouchPad = 0x100000;

/// ScePadData (120 bytes).
struct PadData {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y;  // 0..255, 128 centred, y grows downwards
    uint8_t l2, r2;
    uint16_t padding;
    float orientation[4];  // quaternion x, y, z, w
    float acceleration[3];
    float angular_velocity[3];
    uint8_t touch_count;
    uint8_t touch_padding[7];
    struct {
        uint16_t x, y;
        uint8_t id;
        uint8_t padding[3];
    } touch[2];
    uint8_t connected;
    uint64_t timestamp_us;
    uint8_t extension[16];
    uint8_t connected_count;
    uint8_t reserved[15];
};
static_assert(sizeof(PadData) == 120);

/// Buttons, sticks and triggers read from the host (see src/host_input.hpp for the mapping),
/// with motion and touches when the controller has them (a DualSense).
struct HostPadState {
    uint32_t buttons = 0;
    uint8_t lx = 128, ly = 128, rx = 128, ry = 128;
    uint8_t l2 = 0, r2 = 0;
    bool motion = false;                    // the sensors below are real
    float acceleration[3] = {0, 0, 0};      // g, along x (right), y (up), z (towards the player)
    float angular_velocity[3] = {0, 0, 0};  // rad/s about x (pitch), y (yaw), z (roll)
    uint64_t sensor_time_us = 0;            // the sensors' clock (wraps)
    uint8_t touch_count = 0;
    struct {
        uint16_t x = 0, y = 0;  // 1920 x 943
        uint8_t id = 0;
    } touch[2];
};
/// Scripted input (PS4RL_PAD_SCRIPT=<file>), for unattended runs: timed events merged into
/// what the host controller reports. One event a line, `<seconds> <command> <arguments>`,
/// seconds from the title's first pad read; `#` starts a comment. Commands:
///   down <button> / up <button> / tap <button> (held 0.15 s)
///   stick left|right <x> <y>     0..255, 128 the centre, y growing downwards
///   trigger l2|r2 <0..255>       (the L2 / R2 button is down above 30)
///   accel <x> <y> <z>            accelerometer in g (x right, y up, z towards the player)
///   gyro <x> <y> <z>             angular velocity in rad/s
/// Buttons: cross circle square triangle l1 r1 l2 r2 l3 r3 options touchpad up down left
/// right. Sticks and triggers set by the script replace the controller's; sensors set by it
/// replace the controller's and make the motion real (held sideways: accel 1 0 0).
struct PadScriptEvent {
    double at = 0;
    enum class Kind : uint8_t { Down, Up, Stick, Trigger, Accel, Gyro } kind = Kind::Down;
    uint32_t button = 0;   // Down / Up
    uint8_t which = 0;     // Stick: 0 left, 1 right; Trigger: 0 l2, 1 r2
    float value[3] = {};   // Stick x y, Trigger value, Accel / Gyro x y z
    std::string text;      // the line, for the log
};
struct PadScript {
    std::vector<PadScriptEvent> events;  // in time order
};
/// Parses a script; throws std::invalid_argument("pad script line N: ...") for a bad line.
PS4_API PadScript parse_pad_script(const std::string& text);
/// `state` with the script applied as it stands `seconds` after its start.
PS4_API void apply_pad_script(const PadScript& script, double seconds, HostPadState& state);
/// PS4RL_PAD_LIVE=<file>: input sent while a title runs. Lines appended to the file (the
/// script syntax, their times counted from when they are read) join the script `now` seconds
/// after its start, keeping it in time order. Throws like parse_pad_script.
PS4_API void append_pad_script(PadScript& script, const std::string& text, double now);

/// The XInput-to-DualShock-4 mapping (for tests): wButtons, triggers, thumbs (y upwards).
PS4_API HostPadState map_xinput_state(uint16_t buttons, uint8_t left_trigger, uint8_t right_trigger, int16_t lx,
                                      int16_t ly, int16_t rx, int16_t ry);

/// A DualSense input report (`report[0]` its ID: 0x01 USB, 0x31 Bluetooth) as a pad state,
/// with nominal sensor scales (for tests; src/dualsense.hpp has the layout). False for
/// other reports.
PS4_API bool map_dualsense_report(const uint8_t* report, uint32_t size, HostPadState* out);

/// ScePadControllerInformation (28 bytes).
struct ControllerInformation {
    float touch_pixel_density;  // pixels per millimetre
    uint16_t touch_width, touch_height;
    uint8_t dead_zone_left, dead_zone_right;  // stick dead zones (0..128 from the centre)
    uint8_t connection_type;                  // SCE_PAD_CONNECTION_TYPE_*: 0 local, 2 remote
    uint8_t connected_count;
    int32_t connected;
    int32_t device_class;  // SCE_PAD_DEVICE_CLASS_*: 0 standard pad
    uint8_t reserved[8];
};
static_assert(sizeof(ControllerInformation) == 28);
/// What titles see is a DualShock 4: its touch pad (1920 x 943 at 44.86 px/mm, never
/// touched), stick dead zones of XInput's recommended size (7849 / 8689 of 32767, scaled
/// to 0..128), a locally connected standard pad. kErrorInvalidHandle; NULL throws.
PS4_API int32_t scePadGetControllerInformation(int32_t handle, ControllerInformation* info);

/// ScePadVibrationParam: large (low-frequency) and small (high-frequency) motor, 0..255.
struct VibrationParam {
    uint8_t large_motor, small_motor;
};
/// Sets the rumble: an XInput controller's left / right motors get the large / small values;
/// without a controller nothing moves. The values are kept with the port (pad_vibration).
/// kErrorInvalidHandle; NULL throws.
PS4_API int32_t scePadSetVibration(int32_t handle, const VibrationParam* param);
PS4_API VibrationParam pad_vibration(int32_t handle);

/// The controller state now: a DualSense (USB or Bluetooth), else the first XInput
/// controller, else the keyboard (while a window of the process has focus); idle with
/// PS4RL_HEADLESS=1. The pad is always connected (the keyboard stands in for it). A DualSense
/// gives touches and, while the motion sensor is on (the default), acceleration, angular
/// velocity and an orientation integrated from them (identity at the start and after
/// scePadResetOrientation, level = identity). Others have no motion (identity orientation,
/// no acceleration) and no touches. kErrorInvalidHandle; NULL throws.
PS4_API int32_t scePadReadState(int32_t handle, PadData* data);
/// scePadRead: up to `count` buffered states, newest last. Only the current state is kept, so
/// it returns 1 (0 for count 0). kErrorInvalidHandle; NULL data with count > 0 throws.
PS4_API int32_t scePadRead(int32_t handle, PadData* data, int32_t count);
/// Motion sensor on or off (off: no acceleration, angular velocity or orientation change).
PS4_API int32_t scePadSetMotionSensorState(int32_t handle, bool enable);
/// Tilt correction on or off: the orientation is pulled towards the measured gravity (on, the
/// default) or follows the gyroscope only.
PS4_API int32_t scePadSetTiltCorrectionState(int32_t handle, bool enable);
/// Angular velocity dead band on or off: rates under 0.5 degrees a second read as 0.
PS4_API int32_t scePadSetAngularVelocityDeadbandState(int32_t handle, bool enable);
/// The current orientation becomes the identity.
PS4_API int32_t scePadResetOrientation(int32_t handle);
/// The light bar goes back to its default colour.
PS4_API int32_t scePadResetLightBar(int32_t handle);

/// One orientation step (exposed for tests): quaternion q (x, y, z, w) turned by the angular
/// velocity (rad/s, body axes) over dt seconds and, with tilt correction, pulled towards the
/// measured gravity `accel` (g; level is +y).
PS4_API void integrate_orientation(float q[4], const float angular_velocity[3], const float accel[3], float dt,
                                   bool tilt_correction);

}  // namespace ps4::libScePad

PS4_DECLARE_NID_TABLE(libScePad);
