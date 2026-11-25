// libScePad: hand-written functions. Generated stubs live in libScePad_stubs.gen.cpp.

#include "ps4/libScePad.h"

#include <chrono>
#include <mutex>
#include <stdexcept>
#include <string>

#include "host_input.hpp"
#include "ps4/libSceUserService.h"

namespace {

constexpr int32_t kMainPadHandle = 1;  // the logged-in user's standard port

std::mutex g_lock;
bool g_initialized = false;
bool g_open = false;
ps4::libScePad::PadColor g_light_bar{};
ps4::libScePad::VibrationParam g_vibration{};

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
    data->buttons = s.buttons;
    data->left_x = s.lx;
    data->left_y = s.ly;
    data->right_x = s.rx;
    data->right_y = s.ry;
    data->l2 = s.l2;
    data->r2 = s.r2;
    data->orientation[3] = 1.0f;  // identity: no motion sensors
    data->connected = 1;
    data->timestamp_us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    data->connected_count = 1;
    return PS4_OK;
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

}  // extern "C"

PS4_DEFINE_NID_TABLE(libScePad)
