// libScePad: hand-written functions. Generated stubs live in libScePad_stubs.gen.cpp.

#include "ps4/libScePad.h"

#include <mutex>
#include <stdexcept>
#include <string>

#include "ps4/libSceUserService.h"

namespace {

constexpr int32_t kMainPadHandle = 1;  // the logged-in user's standard port

std::mutex g_lock;
bool g_initialized = false;
bool g_open = false;
ps4::libScePad::PadColor g_light_bar{};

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
    return PS4_OK;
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

int32_t scePadReadState(int32_t, void*) {
    PS4_UNIMPLEMENTED("libScePad", "scePadReadState", "YndgXqQVV7c");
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

PS4_API int32_t PS4_SYSV_ABI scePadReadState(int32_t handle, void* data) {
    return ps4::guest_call<&ps4::libScePad::scePadReadState>("scePadReadState", handle, data);
}
PS4_REGISTER_STUB("YndgXqQVV7c", "scePadReadState", scePadReadState);

PS4_API int32_t PS4_SYSV_ABI scePadSetLightBar(int32_t handle, const ps4::libScePad::PadColor* color) {
    return ps4::guest_call<&ps4::libScePad::scePadSetLightBar>("scePadSetLightBar", handle, color);
}
PS4_REGISTER_NID("RR4novUEENY", "scePadSetLightBar", scePadSetLightBar);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libScePad)
