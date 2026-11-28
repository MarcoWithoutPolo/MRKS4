// libSceShareUtility: hand-written functions. Generated stubs live in libSceShareUtility_stubs.gen.cpp.

#include "ps4/libSceShareUtility.h"

#include <mutex>
#include <stdexcept>

namespace {

struct State {
    std::mutex lock;
    bool initialized = false;
    ps4::libSceShareUtility::SetupCall init{};
    bool advance = false;
    ps4::libSceShareUtility::SetupCall advance_init{};
    std::vector<uint8_t> upload;
};

State& state() {
    static State s;
    return s;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceShareUtility {

int32_t sceShareUtilityInitializeEx2(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.initialized = true;
    s.init = SetupCall{{a, b, c, d}};
    return PS4_OK;
}

int32_t sceShareUtilityAdvanceInitialize(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.advance = true;
    s.advance_init = SetupCall{{a, b, c, d}};
    return PS4_OK;
}

int32_t sceShareUtilityAdvanceSetUploadContentData(const void* data, uint32_t size) {
    if (data == nullptr && size != 0) {
        throw std::invalid_argument("sceShareUtilityAdvanceSetUploadContentData: null data");
    }
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto* p = static_cast<const uint8_t*>(data);
    s.upload.assign(p, p + size);
    return PS4_OK;
}

bool initialized() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.initialized;
}
SetupCall initialize_args() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.init;
}
bool advance_initialized() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.advance;
}
SetupCall advance_initialize_args() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.advance_init;
}
std::vector<uint8_t> upload_content_data() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.upload;
}

}  // namespace ps4::libSceShareUtility

// ---- Guest entry points -------------------------------------------------------
namespace su = ps4::libSceShareUtility;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceShareUtilityInitializeEx2(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return ps4::guest_call<&su::sceShareUtilityInitializeEx2>("sceShareUtilityInitializeEx2", a, b, c, d);
}
PS4_REGISTER_NID("j7DlalBzHh8", "sceShareUtilityInitializeEx2", sceShareUtilityInitializeEx2);

PS4_API int32_t PS4_SYSV_ABI sceShareUtilityAdvanceInitialize(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return ps4::guest_call<&su::sceShareUtilityAdvanceInitialize>("sceShareUtilityAdvanceInitialize", a, b, c, d);
}
PS4_REGISTER_NID("u4bCGkqhOB4", "sceShareUtilityAdvanceInitialize", sceShareUtilityAdvanceInitialize);

PS4_API int32_t PS4_SYSV_ABI sceShareUtilityAdvanceSetUploadContentData(const void* data, uint32_t size) {
    return ps4::guest_call<&su::sceShareUtilityAdvanceSetUploadContentData>("sceShareUtilityAdvanceSetUploadContentData",
                                                                            data, size);
}
PS4_REGISTER_NID("karnJhakdKg", "sceShareUtilityAdvanceSetUploadContentData", sceShareUtilityAdvanceSetUploadContentData);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceShareUtility)
