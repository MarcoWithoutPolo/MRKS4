// Tests for libScePad (AGENTS.md §4): native API ps4::libScePad::*.

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

#include "ps4/libScePad.h"
#include "test_framework.hpp"

namespace pad = ps4::libScePad;

namespace {
void set_headless(bool on) {
#if defined(_WIN32)
    _putenv_s("PS4RL_HEADLESS", on ? "1" : "0");
#else
    setenv("PS4RL_HEADLESS", on ? "1" : "0", 1);
#endif
}
// Every test runs headless: a real controller on the test machine is neither read nor driven.
const bool g_headless = (set_headless(true), true);
}  // namespace

TEST_CASE(scePadInit_scePadOpen_and_scePadClose) {
    CHECK_EQ(pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr), pad::kErrorNotInitialized);
    CHECK_EQ(pad::scePadGetHandle(1, pad::kPortTypeStandard, 0), pad::kErrorNotInitialized);
    CHECK_EQ(pad::scePadInit(), PS4_OK);  // scePadInit
    CHECK(pad::scePadGetHandle(1, pad::kPortTypeStandard, 0) < 0);  // not open: God of War checks < 0
    CHECK_EQ(pad::scePadInit(), PS4_OK);  // again: harmless
    const int32_t h = pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr);  // scePadOpen
    CHECK(h > 0);
    CHECK_EQ(pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr), pad::kErrorAlreadyOpened);
    CHECK_EQ(pad::scePadGetHandle(1, pad::kPortTypeStandard, 0), h);  // scePadGetHandle
    CHECK_THROWS_WITH(pad::scePadGetHandle(2, pad::kPortTypeStandard, 0), "not logged in");
    CHECK_THROWS_WITH(pad::scePadGetHandle(1, 2, 0), "not modelled");
    CHECK_THROWS_WITH(pad::scePadOpen(2, pad::kPortTypeStandard, 0, nullptr), "not logged in");
    CHECK_THROWS_WITH(pad::scePadOpen(1, 2, 0, nullptr), "not modelled");
    CHECK_EQ(pad::scePadClose(h + 1), pad::kErrorInvalidHandle);
    CHECK_EQ(pad::scePadClose(h), PS4_OK);  // scePadClose
    CHECK_EQ(pad::scePadClose(h), pad::kErrorInvalidHandle);
    CHECK_EQ(pad::scePadGetHandle(1, pad::kPortTypeStandard, 0), pad::kErrorInvalidHandle);
    CHECK_EQ(pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr), h);  // reopens
    CHECK_EQ(pad::scePadClose(h), PS4_OK);
}

TEST_CASE(scePadSetLightBar_is_kept_with_the_port) {
    CHECK_EQ(pad::scePadInit(), PS4_OK);
    const int32_t h = pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr);
    const pad::PadColor c{13, 13, 13, 0};  // the test title's colour
    CHECK_EQ(pad::scePadSetLightBar(h, &c), PS4_OK);  // scePadSetLightBar
    CHECK_EQ(int{pad::pad_light_bar(h).g}, 13);
    CHECK_EQ(pad::scePadSetLightBar(h + 1, &c), pad::kErrorInvalidHandle);
    CHECK_THROWS_WITH(pad::scePadSetLightBar(h, nullptr), "null colour");
    CHECK_EQ(pad::scePadClose(h), PS4_OK);
    CHECK_EQ(int{pad::pad_light_bar(h).g}, 0);
}


TEST_CASE(scePadReadState_idle_pad_is_connected) {
    set_headless(true);
    CHECK_EQ(pad::scePadInit(), PS4_OK);
    const int32_t h = pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr);
    pad::PadData d;
    std::memset(&d, 0xAB, sizeof d);
    CHECK_EQ(pad::scePadReadState(h, &d), PS4_OK);  // scePadReadState
    CHECK_EQ(d.buttons, 0u);
    CHECK_EQ(int{d.left_x}, 128);
    CHECK_EQ(int{d.right_y}, 128);
    CHECK_EQ(int{d.connected}, 1);
    CHECK(d.orientation[3] == 1.0f);
    CHECK(d.timestamp_us > 0);
    pad::PadData later{};
    CHECK_EQ(pad::scePadReadState(h, &later), PS4_OK);
    CHECK(later.timestamp_us >= d.timestamp_us);
    CHECK_EQ(pad::scePadReadState(h + 1, &d), pad::kErrorInvalidHandle);
    CHECK_THROWS_WITH(pad::scePadReadState(h, nullptr), "null data");
    CHECK_EQ(pad::scePadClose(h), PS4_OK);
}

TEST_CASE(scePadGetControllerInformation_describes_a_local_dualshock) {
    CHECK_EQ(pad::scePadInit(), PS4_OK);
    const int32_t h = pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr);
    pad::ControllerInformation info;
    std::memset(&info, 0xAB, sizeof info);
    CHECK_EQ(pad::scePadGetControllerInformation(h, &info), PS4_OK);  // scePadGetControllerInformation
    CHECK_EQ(int{info.touch_width}, 1920);
    CHECK_EQ(int{info.touch_height}, 943);
    CHECK_EQ(int{info.dead_zone_left}, 30);
    CHECK_EQ(int{info.dead_zone_right}, 33);
    CHECK_EQ(info.connected, 1);
    CHECK_EQ(info.device_class, 0);
    CHECK_EQ(int{info.connection_type}, 0);
    CHECK_EQ(pad::scePadGetControllerInformation(h + 1, &info), pad::kErrorInvalidHandle);
    CHECK_THROWS_WITH(pad::scePadGetControllerInformation(h, nullptr), "null info");
    CHECK_EQ(pad::scePadClose(h), PS4_OK);
}

TEST_CASE(scePadSetVibration_is_kept_with_the_port) {
    set_headless(true);
    CHECK_EQ(pad::scePadInit(), PS4_OK);
    const int32_t h = pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr);
    const pad::VibrationParam v{200, 40};
    CHECK_EQ(pad::scePadSetVibration(h, &v), PS4_OK);  // scePadSetVibration
    CHECK_EQ(int{pad::pad_vibration(h).large_motor}, 200);
    CHECK_EQ(int{pad::pad_vibration(h).small_motor}, 40);
    CHECK_EQ(pad::scePadSetVibration(h + 1, &v), pad::kErrorInvalidHandle);
    CHECK_THROWS_WITH(pad::scePadSetVibration(h, nullptr), "null param");
    CHECK_EQ(pad::scePadClose(h), PS4_OK);
    CHECK_EQ(int{pad::pad_vibration(h).large_motor}, 0);
}

TEST_CASE(xinput_maps_onto_the_dualshock_layout) {
    // A + LB + Start + D-pad up, left trigger half way, left stick full right and up.
    const pad::HostPadState s = pad::map_xinput_state(0x1000 | 0x0100 | 0x0010 | 0x0001, 128, 10, 32767, 32767, 0, -32768);
    CHECK_EQ(s.buttons, pad::kButtonCross | pad::kButtonL1 | pad::kButtonOptions | pad::kButtonUp | pad::kButtonL2);
    CHECK_EQ(int{s.l2}, 128);
    CHECK_EQ(int{s.r2}, 10);  // below the button threshold: analog only
    CHECK_EQ(int{s.lx}, 255);
    CHECK_EQ(int{s.ly}, 0);    // up on the stick is 0 on the pad
    CHECK_EQ(int{s.rx}, 128);
    CHECK_EQ(int{s.ry}, 255);  // full down
    const pad::HostPadState back = pad::map_xinput_state(0x0020 | 0x2000 | 0x4000 | 0x8000, 0, 255, 0, 0, 0, 0);
    CHECK_EQ(back.buttons, pad::kButtonTouchPad | pad::kButtonCircle | pad::kButtonSquare | pad::kButtonTriangle |
                               pad::kButtonR2);
}

int main() { return tf::run_all(); }

TEST_CASE(dualsense_reports_map_onto_the_dualshock_layout) {
    // USB report 0x01: left stick right, Cross + Triangle, D-pad down-left (hat 5), L1 + R3,
    // touch-pad click, level and still (accelerometer y = 8192 = 1 g), one touch.
    uint8_t r[64] = {};
    r[0] = 0x01;
    uint8_t* s = r + 1;
    s[0] = 255;
    s[1] = 128;
    s[2] = 128;
    s[3] = 0;
    s[4] = 10;
    s[5] = 200;
    s[7] = 0x05 | 0x20 | 0x80;
    s[8] = 0x01 | 0x80;
    s[9] = 0x02;
    s[23] = 8192 & 0xFF;  // accelerometer y
    s[24] = 8192 >> 8;
    s[15] = 0x10;  // gyro pitch: 16 counts, about 1 degree a second
    s[27] = 30;    // sensor time 30 / 3 = 10 us
    s[32] = 0x05;  // touch 0 down, id 5, at x 1000, y 540 of 1080
    s[33] = 1000 & 0xFF;
    s[34] = static_cast<uint8_t>((1000 >> 8) | ((540 & 0x0F) << 4));
    s[35] = 540 >> 4;
    s[36] = 0x80;  // touch 1 up
    pad::HostPadState p;
    CHECK(pad::map_dualsense_report(r, sizeof r, &p));
    CHECK_EQ(int{p.lx}, 255);
    CHECK_EQ(int{p.ry}, 0);
    CHECK_EQ(int{p.l2}, 10);
    CHECK_EQ(int{p.r2}, 200);
    const uint32_t want = pad::kButtonCross | pad::kButtonTriangle | pad::kButtonDown | pad::kButtonLeft | pad::kButtonL1 |
                          pad::kButtonR3 | pad::kButtonTouchPad;
    CHECK_EQ(p.buttons, want);
    CHECK(p.motion);
    CHECK(p.acceleration[1] > 0.99f && p.acceleration[1] < 1.01f);
    CHECK(p.angular_velocity[0] > 0.016f && p.angular_velocity[0] < 0.018f);  // ~1 deg/s in rad/s
    CHECK_EQ(p.sensor_time_us, uint64_t{10});
    CHECK_EQ(int{p.touch_count}, 1);
    CHECK_EQ(int{p.touch[0].x}, 1000);
    CHECK_EQ(int{p.touch[0].y}, 540 * 943 / 1080);
    CHECK_EQ(int{p.touch[0].id}, 5);
    // Bluetooth 0x31 carries the same data one byte later; other reports are not input.
    uint8_t bt[78] = {0x31, 0x00};
    std::memcpy(bt + 2, s, 63);
    pad::HostPadState q;
    CHECK(pad::map_dualsense_report(bt, sizeof bt, &q));
    CHECK_EQ(q.buttons, want);
    uint8_t other[64] = {0x02};
    CHECK(!pad::map_dualsense_report(other, sizeof other, &q));
}

TEST_CASE(orientation_follows_the_gyroscope_and_gravity) {
    // A quarter turn about z (roll) over one second: with no tilt correction the quaternion
    // is a 90-degree rotation about z.
    float q[4] = {0, 0, 0, 1};
    const float w[3] = {0, 0, 3.14159265f / 2}, level[3] = {0, 1, 0};
    for (int i = 0; i < 1000; ++i) pad::integrate_orientation(q, w, level, 0.001f, false);
    CHECK(q[2] > 0.70f && q[2] < 0.72f);
    CHECK(q[3] > 0.70f && q[3] < 0.72f);
    // With tilt correction and no rotation, gravity along x pulls the orientation towards the
    // controller lying on its side; level gravity keeps the identity.
    float r[4] = {0, 0, 0, 1};
    const float still[3] = {0, 0, 0}, side[3] = {1, 0, 0};
    for (int i = 0; i < 5000; ++i) pad::integrate_orientation(r, still, side, 0.002f, true);
    CHECK(r[2] < -0.6f || r[2] > 0.6f);  // turned about z, about 90 degrees
    float id[4] = {0, 0, 0, 1};
    for (int i = 0; i < 100; ++i) pad::integrate_orientation(id, still, level, 0.002f, true);
    CHECK(id[3] > 0.999f);
}

TEST_CASE(scePadRead_and_the_motion_switches) {
    set_headless(true);
    CHECK_EQ(pad::scePadInit(), PS4_OK);
    const int32_t h = pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr);
    pad::PadData d[2];
    CHECK_EQ(pad::scePadRead(h, d, 2), 1);  // scePadRead: the current state only
    CHECK_EQ(int{d[0].connected}, 1);
    CHECK_EQ(pad::scePadRead(h, d, 0), 0);
    CHECK_EQ(pad::scePadRead(h + 1, d, 1), pad::kErrorInvalidHandle);
    CHECK_THROWS_WITH(pad::scePadRead(h, nullptr, 1), "null data");
    CHECK_EQ(pad::scePadSetMotionSensorState(h, false), PS4_OK);           // scePadSetMotionSensorState
    CHECK_EQ(pad::scePadSetTiltCorrectionState(h, false), PS4_OK);         // scePadSetTiltCorrectionState
    CHECK_EQ(pad::scePadSetAngularVelocityDeadbandState(h, true), PS4_OK); // scePadSetAngularVelocityDeadbandState
    CHECK_EQ(pad::scePadResetOrientation(h), PS4_OK);                      // scePadResetOrientation
    CHECK_EQ(pad::scePadReadState(h, &d[0]), PS4_OK);
    CHECK(d[0].orientation[3] == 1.0f);
    const pad::PadColor red{255, 0, 0, 0};
    CHECK_EQ(pad::scePadSetLightBar(h, &red), PS4_OK);
    CHECK_EQ(pad::scePadResetLightBar(h), PS4_OK);  // scePadResetLightBar
    CHECK_EQ(int{pad::pad_light_bar(h).r}, 0);
    CHECK_EQ(int{pad::pad_light_bar(h).b}, 64);
    CHECK_EQ(pad::scePadSetMotionSensorState(h + 1, true), pad::kErrorInvalidHandle);
    CHECK_EQ(pad::scePadSetMotionSensorState(h, true), PS4_OK);
    CHECK_EQ(pad::scePadSetTiltCorrectionState(h, true), PS4_OK);
    CHECK_EQ(pad::scePadSetAngularVelocityDeadbandState(h, false), PS4_OK);
    CHECK_EQ(pad::scePadClose(h), PS4_OK);
}

TEST_CASE(pad_scripts_parse_and_apply_timed_input) {
    // parse_pad_script / apply_pad_script (PS4RL_PAD_SCRIPT): taps release after 0.15 s, holds
    // last until "up", sticks / triggers / sensors replace the controller's from their time on.
    const pad::PadScript script = pad::parse_pad_script(
        "# hold the controller sideways, then spray\n"
        "1.0  tap cross\n"
        "2    down r1   # held\n"
        "3    up r1\n"
        "\n"
        "4    stick left 255 128\n"
        "5    trigger r2 200\n"
        "6    accel 1 0 0\n");
    CHECK_EQ(script.events.size(), 7u);  // the tap adds its release
    pad::HostPadState s;
    pad::apply_pad_script(script, 0.5, s);
    CHECK_EQ(s.buttons, 0u);
    s = {};
    pad::apply_pad_script(script, 1.1, s);
    CHECK_EQ(s.buttons, pad::kButtonCross);
    s = {};
    pad::apply_pad_script(script, 1.2, s);
    CHECK_EQ(s.buttons, 0u);  // released
    s = {};
    s.buttons = pad::kButtonSquare;  // the controller's buttons stay
    pad::apply_pad_script(script, 2.5, s);
    CHECK_EQ(s.buttons, pad::kButtonSquare | pad::kButtonR1);
    s = {};
    pad::apply_pad_script(script, 6.5, s);
    CHECK_EQ(s.buttons, pad::kButtonR2);  // the trigger past its threshold
    CHECK_EQ(s.lx, 255);
    CHECK_EQ(s.ly, 128);
    CHECK_EQ(s.r2, 200);
    CHECK(s.motion);
    CHECK_EQ(s.acceleration[0], 1.0f);
    CHECK_EQ(s.sensor_time_us, uint64_t{6500000});
    // append_pad_script (PS4RL_PAD_LIVE): lines sent at 10 s count from then, in time order.
    pad::PadScript live = script;
    pad::append_pad_script(live, "0 tap circle\n0.5 tap down\n", 10.0);
    CHECK_EQ(live.events.size(), 11u);
    s = {};
    pad::apply_pad_script(live, 10.05, s);
    CHECK_EQ(s.buttons & pad::kButtonCircle, pad::kButtonCircle);
    s = {};
    pad::apply_pad_script(live, 10.55, s);
    CHECK_EQ(s.buttons & (pad::kButtonCircle | pad::kButtonDown), pad::kButtonDown);
    pad::append_pad_script(live, "0 tap cross\n", 3.0);  // an earlier time still sorts in place
    CHECK(std::is_sorted(live.events.begin(), live.events.end(), [](const pad::PadScriptEvent& a, const pad::PadScriptEvent& b) { return a.at < b.at; }));
    CHECK_THROWS_WITH(pad::append_pad_script(live, "0 press cross\n", 11.0), "unknown command press");
    CHECK_THROWS_WITH(pad::parse_pad_script("1 tap cross\n2 press cross\n"), "pad script line 2: unknown command press");
    CHECK_THROWS_WITH(pad::parse_pad_script("x tap cross\n"), "line 1: expected a time");
    CHECK_THROWS_WITH(pad::parse_pad_script("1 tap select\n"), "unknown button");
    CHECK_THROWS_WITH(pad::parse_pad_script("1 stick left 300 0\n"), "values are 0..255");
}
