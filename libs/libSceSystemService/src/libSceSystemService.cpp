// libSceSystemService: hand-written functions. Generated stubs live in
// libSceSystemService_stubs.gen.cpp.

#include "ps4/libSceSystemService.h"

#include <atomic>
#include <cstring>
#include <stdexcept>
#include <string>

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceSystemService {

int32_t sceSystemServiceParamGetInt(int32_t param_id, int32_t* value) {
    if (value == nullptr) throw std::invalid_argument("sceSystemServiceParamGetInt: null value");
    switch (param_id) {
        case kParamLang: *value = kLangEnglishUs; return PS4_OK;
        case kParamDateFormat: *value = kDateFormatMmDdYyyy; return PS4_OK;
        case kParamTimeFormat: *value = kTimeFormat12Hour; return PS4_OK;
        case kParamGameParentalLevel: *value = kParentalOff; return PS4_OK;
        case kParamEnterButtonAssign: *value = kEnterButtonCross; return PS4_OK;
        case kParamTimeZone:
        case kParamSummertime:
            throw std::runtime_error("sceSystemServiceParamGetInt: parameter " + std::to_string(param_id) +
                                     " (time zone / summer time) is not modelled yet");
        default:
            throw std::runtime_error("sceSystemServiceParamGetInt: parameter " + std::to_string(param_id) +
                                     " is not an integer setting we model");
    }
}

int32_t sceSystemServiceParamGetString(int32_t param_id, char* buf, size_t size) {
    if (buf == nullptr) throw std::invalid_argument("sceSystemServiceParamGetString: null buffer");
    if (param_id != kParamSystemName) {
        throw std::runtime_error("sceSystemServiceParamGetString: parameter " + std::to_string(param_id) +
                                 " is not a string setting we model");
    }
    const std::size_t n = std::strlen(kSystemName);
    if (size < n + 1) {
        throw std::runtime_error("sceSystemServiceParamGetString: buffer of " + std::to_string(size) +
                                 " bytes is too small for the system name");
    }
    std::memcpy(buf, kSystemName, n + 1);
    return PS4_OK;
}

int32_t sceSystemServiceGetDisplaySafeAreaInfo(DisplaySafeAreaInfo* info) {
    if (info == nullptr) throw std::invalid_argument("sceSystemServiceGetDisplaySafeAreaInfo: null info");
    info->ratio = kSafeAreaRatio;
    return PS4_OK;
}

namespace {
std::atomic<bool> g_splash_hidden{false};
}  // namespace

int32_t sceSystemServiceHideSplashScreen() {
    g_splash_hidden = true;
    return PS4_OK;
}

bool splash_hidden() { return g_splash_hidden; }

int32_t sceSystemServiceGetHdrToneMapLuminance(HdrToneMapLuminance* luminance) {
    if (luminance == nullptr) throw std::invalid_argument("sceSystemServiceGetHdrToneMapLuminance: null output");
    *luminance = {kUncalibratedPeakNits, kUncalibratedPeakNits, kUncalibratedMinNits};
    return PS4_OK;
}

int32_t sceSystemServiceGetStatus(SystemServiceStatus* status) {
    if (status == nullptr) throw std::invalid_argument("sceSystemServiceGetStatus: null status");
    status->event_count = 0;
    status->system_ui_overlaid = 0;
    status->in_background = 0;
    status->cpu_mode7_cpu_normal = 0;
    status->live_streaming_on_air = 0;
    status->out_of_vr_play_area = 0;
    return PS4_OK;
}

int32_t sceSystemServiceReceiveEvent(void* event) {
    if (event == nullptr) return kErrorParameter;
    return kErrorNoEvent;
}

}  // namespace ps4::libSceSystemService

// ---- Guest entry points -------------------------------------------------------
namespace ss = ps4::libSceSystemService;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceSystemServiceParamGetInt(int32_t param_id, int32_t* value) {
    return ps4::guest_call<&ss::sceSystemServiceParamGetInt>("sceSystemServiceParamGetInt", param_id, value);
}
PS4_REGISTER_NID("fZo48un7LK4", "sceSystemServiceParamGetInt", sceSystemServiceParamGetInt);

PS4_API int32_t PS4_SYSV_ABI sceSystemServiceParamGetString(int32_t param_id, char* buf, size_t size) {
    return ps4::guest_call<&ss::sceSystemServiceParamGetString>("sceSystemServiceParamGetString", param_id, buf, size);
}
PS4_REGISTER_NID("SsC-m-S9JTA", "sceSystemServiceParamGetString", sceSystemServiceParamGetString);

PS4_API int32_t PS4_SYSV_ABI sceSystemServiceGetDisplaySafeAreaInfo(ss::DisplaySafeAreaInfo* info) {
    return ps4::guest_call<&ss::sceSystemServiceGetDisplaySafeAreaInfo>("sceSystemServiceGetDisplaySafeAreaInfo",
                                                                       info);
}
PS4_REGISTER_NID("1n37q1Bvc5Y", "sceSystemServiceGetDisplaySafeAreaInfo", sceSystemServiceGetDisplaySafeAreaInfo);

PS4_API int32_t PS4_SYSV_ABI sceSystemServiceGetStatus(ss::SystemServiceStatus* status) {
    return ps4::guest_call<&ss::sceSystemServiceGetStatus>("sceSystemServiceGetStatus", status);
}
PS4_REGISTER_NID("rPo6tV8D9bM", "sceSystemServiceGetStatus", sceSystemServiceGetStatus);

PS4_API int32_t PS4_SYSV_ABI sceSystemServiceReceiveEvent(void* event) {
    return ps4::guest_call<&ss::sceSystemServiceReceiveEvent>("sceSystemServiceReceiveEvent", event);
}
PS4_REGISTER_NID("656LMQSrg6U", "sceSystemServiceReceiveEvent", sceSystemServiceReceiveEvent);

PS4_API int32_t PS4_SYSV_ABI sceSystemServiceHideSplashScreen(void) {
    return ps4::guest_call<&ss::sceSystemServiceHideSplashScreen>("sceSystemServiceHideSplashScreen");
}
PS4_REGISTER_NID("Vo5V8KAwCmk", "sceSystemServiceHideSplashScreen", sceSystemServiceHideSplashScreen);

PS4_API int32_t PS4_SYSV_ABI sceSystemServiceGetHdrToneMapLuminance(ss::HdrToneMapLuminance* luminance) {
    return ps4::guest_call<&ss::sceSystemServiceGetHdrToneMapLuminance>("sceSystemServiceGetHdrToneMapLuminance",
                                                                        luminance);
}
PS4_REGISTER_NID("mPpPxv5CZt4", "sceSystemServiceGetHdrToneMapLuminance", sceSystemServiceGetHdrToneMapLuminance);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceSystemService)
