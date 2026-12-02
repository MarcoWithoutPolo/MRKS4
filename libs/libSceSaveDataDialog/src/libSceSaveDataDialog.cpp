// libSceSaveDataDialog: hand-written functions. Generated stubs live in
// libSceSaveDataDialog_stubs.gen.cpp.

#include "ps4/libSceSaveDataDialog.h"

#include <mutex>

#include "ps4/libSceCommonDialog.h"

namespace {
std::mutex g_lock;
bool g_initialized = false;
}  // namespace

namespace ps4::libSceSaveDataDialog {

int32_t sceSaveDataDialogInitialize() {
    if (!libSceCommonDialog::initialized()) return kErrorNotSystemInitialized;
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_initialized) return kErrorAlreadyInitialized;
    g_initialized = true;
    return PS4_OK;
}

int32_t sceSaveDataDialogGetStatus() {
    const std::lock_guard<std::mutex> guard(g_lock);
    return g_initialized ? kStatusInitialized : kStatusNone;
}

int32_t sceSaveDataDialogUpdateStatus() { return sceSaveDataDialogGetStatus(); }

int32_t sceSaveDataDialogTerminate() {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (!g_initialized) return kErrorNotInitialized;
    g_initialized = false;
    return PS4_OK;
}

}  // namespace ps4::libSceSaveDataDialog

// ---- Guest entry points -------------------------------------------------------
namespace sd = ps4::libSceSaveDataDialog;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceSaveDataDialogInitialize(void) {
    return ps4::guest_call<&sd::sceSaveDataDialogInitialize>("sceSaveDataDialogInitialize");
}
PS4_REGISTER_NID("s9e3+YpRnzw", "sceSaveDataDialogInitialize", sceSaveDataDialogInitialize);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataDialogGetStatus(void) {
    return ps4::guest_call<&sd::sceSaveDataDialogGetStatus>("sceSaveDataDialogGetStatus");
}
PS4_REGISTER_NID("ERKzksauAJA", "sceSaveDataDialogGetStatus", sceSaveDataDialogGetStatus);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataDialogUpdateStatus(void) {
    return ps4::guest_call<&sd::sceSaveDataDialogUpdateStatus>("sceSaveDataDialogUpdateStatus");
}
PS4_REGISTER_NID("KK3Bdg1RWK0", "sceSaveDataDialogUpdateStatus", sceSaveDataDialogUpdateStatus);

PS4_API int32_t PS4_SYSV_ABI sceSaveDataDialogTerminate(void) {
    return ps4::guest_call<&sd::sceSaveDataDialogTerminate>("sceSaveDataDialogTerminate");
}
PS4_REGISTER_NID("YuH2FA7azqQ", "sceSaveDataDialogTerminate", sceSaveDataDialogTerminate);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceSaveDataDialog)
