// libScePad: hand-written functions. Generated stubs live in libScePad_stubs.gen.cpp.

#include "ps4/libScePad.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <string>

#include "dualsense.hpp"
#include "host_input.hpp"
#include "ps4/libSceUserService.h"

namespace {

constexpr int32_t kMainPadHandle = 1;  // the logged-in user's standard port

std::mutex g_lock;
bool g_initialized = false;
bool g_open = false;
ps4::libScePad::PadColor g_light_bar{};
ps4::libScePad::VibrationParam g_vibration{};
constexpr ps4::libScePad::PadColor kDefaultLightBar{0, 0, 64, 0};  // a dim blue, as for the first user
bool g_motion = true, g_tilt = true, g_deadband = false;
float g_orientation[4] = {0, 0, 0, 1};
uint64_t g_last_sensor_us = 0;
bool g_have_sensor_time = false;

void send_output() {  // rumble and light bar to a DualSense, when one is connected
    ps4::padinput::set_dualsense_output(g_vibration.large_motor, g_vibration.small_motor, g_light_bar.r, g_light_bar.g,
                                        g_light_bar.b);
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libScePad {

int32_t scePadInit() {
    const std::lock_guard<std::mutex> guard(g_lock);
    g_initialized = true;
    return PS4_OK;
}

int32_t scePadOpen(int32_t user_id, int32_t type, int32_t index, const void* param) {
    if (user_id != libSceUserService::kUserId) {
        throw std::invalid_argument("scePadOpen: user " + std::to_string(user_id) + " is not logged in");
    }
    if (type != kPortTypeStandard || index != 0 || param != nullptr) {
        throw std::runtime_error("scePadOpen: port type " + std::to_string(type) + " index " + std::to_string(index) +
                                 (param != nullptr ? " with a param" : "") + " is not modelled yet");
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    if (!g_initialized) return kErrorNotInitialized;
    if (g_open) return kErrorAlreadyOpened;
    g_open = true;
    return kMainPadHandle;
}

int32_t scePadGetHandle(int32_t user_id, int32_t type, int32_t index) {
    if (user_id != libSceUserService::kUserId) {
        throw std::invalid_argument("scePadGetHandle: user " + std::to_string(user_id) + " is not logged in");
    }
    if (type != kPortTypeStandard || index != 0) {
        throw std::runtime_error("scePadGetHandle: port type " + std::to_string(type) + " index " +
                                 std::to_string(index) + " is not modelled yet");
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    if (!g_initialized) return kErrorNotInitialized;
    return g_open ? kMainPadHandle : kErrorInvalidHandle;
}

int32_t scePadClose(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainPadHandle || !g_open) return kErrorInvalidHandle;
    g_open = false;
    g_light_bar = {};
    g_vibration = {};
    padinput::set_host_vibration(0, 0);  // a closed port stops rumbling
    return PS4_OK;
}

int32_t scePadSetVibration(int32_t handle, const VibrationParam* param) {
    if (param == nullptr) throw std::invalid_argument("scePadSetVibration: null param");
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (handle != kMainPadHandle || !g_open) return kErrorInvalidHandle;
        g_vibration = *param;
    }
    padinput::set_host_vibration(param->large_motor, param->small_motor);
    const std::lock_guard<std::mutex> guard(g_lock);
    send_output();
    return PS4_OK;
}

VibrationParam pad_vibration(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return handle == kMainPadHandle && g_open ? g_vibration : VibrationParam{};
}

int32_t scePadSetLightBar(int32_t handle, const PadColor* color) {
    if (color == nullptr) throw std::invalid_argument("scePadSetLightBar: null colour");
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainPadHandle || !g_open) return kErrorInvalidHandle;
    g_light_bar = *color;
    send_output();
    return PS4_OK;
}

PadColor pad_light_bar(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return handle == kMainPadHandle && g_open ? g_light_bar : PadColor{};
}

int32_t scePadGetControllerInformation(int32_t handle, ControllerInformation* info) {
    if (info == nullptr) throw std::invalid_argument("scePadGetControllerInformation: null info");
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainPadHandle || !g_open) return kErrorInvalidHandle;
    *info = ControllerInformation{};
    info->touch_pixel_density = 44.86f;
    info->touch_width = 1920;
    info->touch_height = 943;
    info->dead_zone_left = static_cast<uint8_t>(7849 * 128 / 32767);
    info->dead_zone_right = static_cast<uint8_t>(8689 * 128 / 32767);
    info->connection_type = 0;
    info->connected_count = 1;
    info->connected = 1;
    info->device_class = 0;
    return PS4_OK;
}

bool map_dualsense_report(const uint8_t* report, uint32_t size, HostPadState* out) {
    if (report == nullptr || out == nullptr || size == 0) return false;
    return padinput::parse_dualsense_input(report, size, padinput::DualSenseCalibration{}, out);
}

HostPadState map_xinput_state(uint16_t buttons, uint8_t left_trigger, uint8_t right_trigger, int16_t lx, int16_t ly,
                              int16_t rx, int16_t ry) {
    return padinput::from_xinput(buttons, left_trigger, right_trigger, lx, ly, rx, ry);
}

int32_t scePadReadState(int32_t handle, PadData* data) {
    if (data == nullptr) throw std::invalid_argument("scePadReadState: null data");
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (handle != kMainPadHandle || !g_open) return kErrorInvalidHandle;
    }
    const HostPadState s = padinput::read_host_pad();
    *data = PadData{};
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (s.motion && g_motion) {
            // Integrate the orientation over the sensors' own clock (wrapping 32-bit / 3).
            float dt = 0.0f;
            if (g_have_sensor_time) {
                const uint64_t span = (1ull << 32) / 3;
                const uint64_t delta = (s.sensor_time_us + span - g_last_sensor_us) % span;
                dt = static_cast<float>(std::min<uint64_t>(delta, 100000)) * 1e-6f;
            }
            g_last_sensor_us = s.sensor_time_us;
            g_have_sensor_time = true;
            float w[3] = {s.angular_velocity[0], s.angular_velocity[1], s.angular_velocity[2]};
            if (g_deadband) {
                for (float& v : w) {
                    if (std::fabs(v) < 0.5f * 3.14159265f / 180.0f) v = 0.0f;
                }
            }
            integrate_orientation(g_orientation, w, s.acceleration, dt, g_tilt);
            for (int i = 0; i < 3; ++i) {
                data->acceleration[i] = s.acceleration[i];
                data->angular_velocity[i] = w[i];
            }
            for (int i = 0; i < 4; ++i) data->orientation[i] = g_orientation[i];
        } else {
            data->orientation[3] = 1.0f;  // identity: no motion sensors (or switched off)
        }
    }
    // PS4RL_PAD_TRACE=1: the motion and touches the title gets, once a second.
    static const bool trace = [] {
        const char* v = std::getenv("PS4RL_PAD_TRACE");
        return v != nullptr && *v == '1';
    }();
    if (trace) {
        static auto next = std::chrono::steady_clock::now();
        if (std::chrono::steady_clock::now() >= next) {
            next += std::chrono::seconds(1);
            std::fprintf(stderr, "[ps4] pad: buttons %06x accel %.2f %.2f %.2f gyro %.2f %.2f %.2f quat %.2f %.2f %.2f %.2f touches %u\n",
                         s.buttons, data->acceleration[0], data->acceleration[1], data->acceleration[2], data->angular_velocity[0],
                         data->angular_velocity[1], data->angular_velocity[2], data->orientation[0], data->orientation[1],
                         data->orientation[2], data->orientation[3], s.touch_count);
        }
    }
    data->touch_count = s.touch_count;
    for (int t = 0; t < s.touch_count && t < 2; ++t) {
        data->touch[t].x = s.touch[t].x;
        data->touch[t].y = s.touch[t].y;
        data->touch[t].id = s.touch[t].id;
    }
    data->buttons = s.buttons;
    data->left_x = s.lx;
    data->left_y = s.ly;
    data->right_x = s.rx;
    data->right_y = s.ry;
    data->l2 = s.l2;
    data->r2 = s.r2;
    data->connected = 1;
    data->timestamp_us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    data->connected_count = 1;
    return PS4_OK;
}

int32_t scePadRead(int32_t handle, PadData* data, int32_t count) {
    if (count <= 0) {
        const std::lock_guard<std::mutex> guard(g_lock);
        return handle == kMainPadHandle && g_open ? 0 : kErrorInvalidHandle;
    }
    if (data == nullptr) throw std::invalid_argument("scePadRead: null data");
    const int32_t r = scePadReadState(handle, data);
    return r < 0 ? r : 1;
}

namespace {
int32_t set_flag(int32_t handle, bool* flag, bool value) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainPadHandle || !g_open) return kErrorInvalidHandle;
    *flag = value;
    return PS4_OK;
}
}  // namespace

int32_t scePadSetMotionSensorState(int32_t handle, bool enable) { return set_flag(handle, &g_motion, enable); }
int32_t scePadSetTiltCorrectionState(int32_t handle, bool enable) { return set_flag(handle, &g_tilt, enable); }
int32_t scePadSetAngularVelocityDeadbandState(int32_t handle, bool enable) { return set_flag(handle, &g_deadband, enable); }

int32_t scePadResetOrientation(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainPadHandle || !g_open) return kErrorInvalidHandle;
    g_orientation[0] = g_orientation[1] = g_orientation[2] = 0.0f;
    g_orientation[3] = 1.0f;
    return PS4_OK;
}

int32_t scePadResetLightBar(int32_t handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (handle != kMainPadHandle || !g_open) return kErrorInvalidHandle;
    g_light_bar = kDefaultLightBar;
    send_output();
    return PS4_OK;
}

void integrate_orientation(float q[4], const float w[3], const float a[3], float dt, bool tilt_correction) {
    // A complementary filter: the body-frame rates turn q (dq = q * (0, w) / 2); with tilt
    // correction, the error between the measured gravity direction and the one q predicts
    // (level is +y up) is fed back into the rates.
    float wx = w[0], wy = w[1], wz = w[2];
    const float an = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (tilt_correction && an > 0.5f && an < 1.5f) {
        const float x = q[0], y = q[1], z = q[2], s = q[3];
        // Up (0, 1, 0) seen in the body frame: the rotation's inverse applied to it.
        const float vx = 2.0f * (x * y + s * z);
        const float vy = s * s - x * x + y * y - z * z;
        const float vz = 2.0f * (y * z - s * x);
        const float ax = a[0] / an, ay = a[1] / an, az = a[2] / an;
        const float ex = ay * vz - az * vy, ey = az * vx - ax * vz, ez = ax * vy - ay * vx;
        constexpr float kGain = 2.0f;
        wx += kGain * ex;
        wy += kGain * ey;
        wz += kGain * ez;
    }
    const float h = 0.5f * dt;
    const float x = q[0], y = q[1], z = q[2], s = q[3];
    q[0] = x + h * (s * wx + y * wz - z * wy);
    q[1] = y + h * (s * wy + z * wx - x * wz);
    q[2] = z + h * (s * wz + x * wy - y * wx);
    q[3] = s + h * (-x * wx - y * wy - z * wz);
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 0.0f) {
        for (int i = 0; i < 4; ++i) q[i] /= n;
    } else {
        q[0] = q[1] = q[2] = 0.0f;
        q[3] = 1.0f;
    }
}

}  // namespace ps4::libScePad

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI scePadInit(void) {
    return ps4::guest_call<&ps4::libScePad::scePadInit>("scePadInit");
}
PS4_REGISTER_NID("hv1luiJrqQM", "scePadInit", scePadInit);

PS4_API int32_t PS4_SYSV_ABI scePadOpen(int32_t user_id, int32_t type, int32_t index, const void* param) {
    return ps4::guest_call<&ps4::libScePad::scePadOpen>("scePadOpen", user_id, type, index, param);
}
PS4_REGISTER_NID("xk0AcarP3V4", "scePadOpen", scePadOpen);

PS4_API int32_t PS4_SYSV_ABI scePadGetHandle(int32_t user_id, int32_t type, int32_t index) {
    return ps4::guest_call<&ps4::libScePad::scePadGetHandle>("scePadGetHandle", user_id, type, index);
}
PS4_REGISTER_NID("u1GRHp+oWoY", "scePadGetHandle", scePadGetHandle);

PS4_API int32_t PS4_SYSV_ABI scePadClose(int32_t handle) {
    return ps4::guest_call<&ps4::libScePad::scePadClose>("scePadClose", handle);
}
PS4_REGISTER_NID("6ncge5+l5Qs", "scePadClose", scePadClose);

PS4_API int32_t PS4_SYSV_ABI scePadReadState(int32_t handle, ps4::libScePad::PadData* data) {
    return ps4::guest_call<&ps4::libScePad::scePadReadState>("scePadReadState", handle, data);
}
PS4_REGISTER_NID("YndgXqQVV7c", "scePadReadState", scePadReadState);

PS4_API int32_t PS4_SYSV_ABI scePadSetLightBar(int32_t handle, const ps4::libScePad::PadColor* color) {
    return ps4::guest_call<&ps4::libScePad::scePadSetLightBar>("scePadSetLightBar", handle, color);
}
PS4_REGISTER_NID("RR4novUEENY", "scePadSetLightBar", scePadSetLightBar);

PS4_API int32_t PS4_SYSV_ABI scePadGetControllerInformation(int32_t handle,
                                                            ps4::libScePad::ControllerInformation* info) {
    return ps4::guest_call<&ps4::libScePad::scePadGetControllerInformation>("scePadGetControllerInformation", handle,
                                                                            info);
}
PS4_REGISTER_NID("gjP9-KQzoUk", "scePadGetControllerInformation", scePadGetControllerInformation);

PS4_API int32_t PS4_SYSV_ABI scePadSetVibration(int32_t handle, const ps4::libScePad::VibrationParam* param) {
    return ps4::guest_call<&ps4::libScePad::scePadSetVibration>("scePadSetVibration", handle, param);
}
PS4_REGISTER_NID("yFVnOdGxvZY", "scePadSetVibration", scePadSetVibration);

PS4_API int32_t PS4_SYSV_ABI scePadRead(int32_t handle, ps4::libScePad::PadData* data, int32_t count) {
    return ps4::guest_call<&ps4::libScePad::scePadRead>("scePadRead", handle, data, count);
}
PS4_REGISTER_NID("q1cHNfGycLI", "scePadRead", scePadRead);

PS4_API int32_t PS4_SYSV_ABI scePadSetMotionSensorState(int32_t handle, bool enable) {
    return ps4::guest_call<&ps4::libScePad::scePadSetMotionSensorState>("scePadSetMotionSensorState", handle, enable);
}
PS4_REGISTER_NID("clVvL4ZDntw", "scePadSetMotionSensorState", scePadSetMotionSensorState);

PS4_API int32_t PS4_SYSV_ABI scePadSetTiltCorrectionState(int32_t handle, bool enable) {
    return ps4::guest_call<&ps4::libScePad::scePadSetTiltCorrectionState>("scePadSetTiltCorrectionState", handle, enable);
}
PS4_REGISTER_NID("vDLMoJLde8I", "scePadSetTiltCorrectionState", scePadSetTiltCorrectionState);

PS4_API int32_t PS4_SYSV_ABI scePadSetAngularVelocityDeadbandState(int32_t handle, bool enable) {
    return ps4::guest_call<&ps4::libScePad::scePadSetAngularVelocityDeadbandState>("scePadSetAngularVelocityDeadbandState",
                                                                                   handle, enable);
}
PS4_REGISTER_NID("r44mAxdSG+U", "scePadSetAngularVelocityDeadbandState", scePadSetAngularVelocityDeadbandState);

PS4_API int32_t PS4_SYSV_ABI scePadResetOrientation(int32_t handle) {
    return ps4::guest_call<&ps4::libScePad::scePadResetOrientation>("scePadResetOrientation", handle);
}
PS4_REGISTER_NID("rIZnR6eSpvk", "scePadResetOrientation", scePadResetOrientation);

PS4_API int32_t PS4_SYSV_ABI scePadResetLightBar(int32_t handle) {
    return ps4::guest_call<&ps4::libScePad::scePadResetLightBar>("scePadResetLightBar", handle);
}
PS4_REGISTER_NID("DscD1i9HX1w", "scePadResetLightBar", scePadResetLightBar);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libScePad)
