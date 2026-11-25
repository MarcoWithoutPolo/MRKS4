// Tests for libScePad (AGENTS.md §4): native API ps4::libScePad::*.

#include <cstdlib>
#include <cstring>
#include <stdexcept>

#include "ps4/libScePad.h"
#include "test_framework.hpp"

namespace pad = ps4::libScePad;

TEST_CASE(scePadInit_scePadOpen_and_scePadClose) {
    CHECK_EQ(pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr), pad::kErrorNotInitialized);
    CHECK_EQ(pad::scePadInit(), PS4_OK);  // scePadInit
    CHECK_EQ(pad::scePadInit(), PS4_OK);  // again: harmless
    const int32_t h = pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr);  // scePadOpen
    CHECK(h > 0);
    CHECK_EQ(pad::scePadOpen(1, pad::kPortTypeStandard, 0, nullptr), pad::kErrorAlreadyOpened);
    CHECK_THROWS_WITH(pad::scePadOpen(2, pad::kPortTypeStandard, 0, nullptr), "not logged in");
    CHECK_THROWS_WITH(pad::scePadOpen(1, 2, 0, nullptr), "not modelled");
    CHECK_EQ(pad::scePadClose(h + 1), pad::kErrorInvalidHandle);
    CHECK_EQ(pad::scePadClose(h), PS4_OK);  // scePadClose
    CHECK_EQ(pad::scePadClose(h), pad::kErrorInvalidHandle);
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

namespace {
void set_headless(bool on) {
#if defined(_WIN32)
    _putenv_s("PS4RL_HEADLESS", on ? "1" : "0");
#else
    setenv("PS4RL_HEADLESS", on ? "1" : "0", 1);
#endif
}
}  // namespace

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
