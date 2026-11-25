// libSceSaveData: hand-written functions. Generated stubs live in libSceSaveData_stubs.gen.cpp.

#include "ps4/libSceSaveData.h"

#include <atomic>
#include <stdexcept>

namespace {
std::atomic<bool> g_initialized{false};
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceSaveData {

int32_t sceSaveDataInitialize3(const void* /*params: titles pass NULL*/) {
    bool expected = false;
    if (!g_initialized.compare_exchange_strong(expected, true)) {
        throw std::runtime_error("sceSaveDataInitialize3 while already initialized (error code not modelled)");
    }
    return PS4_OK;
}

int32_t sceSaveDataTerminate() {
    bool expected = true;
    if (!g_initialized.compare_exchange_strong(expected, false)) {
        throw std::runtime_error("sceSaveDataTerminate without initialization (error code not modelled)");
    }
    return PS4_OK;
}

bool initialized() { return g_initialized.load(); }

}  // namespace ps4::libSceSaveData

// ---- Guest entry points -------------------------------------------------------
namespace sd = ps4::libSceSaveData;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceSaveDataInitialize3(const void* params) {
    return ps4::guest_call<&sd::sceSaveDataInitialize3>("sceSaveDataInitialize3", params);
}
PS4_REGISTER_NID("TywrFKCoLGY", "sceSaveDataInitialize3", sceSaveDataInitialize3);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataTerminate(void) {
    return ps4::guest_call<&sd::sceSaveDataTerminate>("sceSaveDataTerminate");
}
PS4_REGISTER_NID("yKDy8S5yLA0", "sceSaveDataTerminate", sceSaveDataTerminate);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceSaveData)
