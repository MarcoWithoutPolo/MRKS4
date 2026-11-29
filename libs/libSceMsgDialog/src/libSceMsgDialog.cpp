// libSceMsgDialog: hand-written functions. Generated stubs live in libSceMsgDialog_stubs.gen.cpp.

#include "ps4/libSceMsgDialog.h"

#include <mutex>

#include "ps4/libSceCommonDialog.h"

namespace {
std::mutex g_lock;
bool g_initialized = false;
}  // namespace

namespace ps4::libSceMsgDialog {

int32_t sceMsgDialogInitialize() {
    if (!libSceCommonDialog::initialized()) return kErrorNotSystemInitialized;
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_initialized) return kErrorAlreadyInitialized;
    g_initialized = true;
    return PS4_OK;
}

int32_t sceMsgDialogGetStatus() {
    const std::lock_guard<std::mutex> guard(g_lock);
    return g_initialized ? kStatusInitialized : kStatusNone;
}

int32_t sceMsgDialogUpdateStatus() { return sceMsgDialogGetStatus(); }

int32_t sceMsgDialogTerminate() {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (!g_initialized) return kErrorNotInitialized;
    g_initialized = false;
    return PS4_OK;
}

}  // namespace ps4::libSceMsgDialog

// ---- Guest entry points -------------------------------------------------------
namespace md = ps4::libSceMsgDialog;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceMsgDialogInitialize(void) {
    return ps4::guest_call<&md::sceMsgDialogInitialize>("sceMsgDialogInitialize");
}
PS4_REGISTER_NID("lDqxaY1UbEo", "sceMsgDialogInitialize", sceMsgDialogInitialize);

PS4_API int32_t PS4_SYSV_ABI sceMsgDialogGetStatus(void) {
    return ps4::guest_call<&md::sceMsgDialogGetStatus>("sceMsgDialogGetStatus");
}
PS4_REGISTER_NID("CWVW78Qc3fI", "sceMsgDialogGetStatus", sceMsgDialogGetStatus);

PS4_API int32_t PS4_SYSV_ABI sceMsgDialogUpdateStatus(void) {
    return ps4::guest_call<&md::sceMsgDialogUpdateStatus>("sceMsgDialogUpdateStatus");
}
PS4_REGISTER_NID("6fIC3XKt2k0", "sceMsgDialogUpdateStatus", sceMsgDialogUpdateStatus);

PS4_API int32_t PS4_SYSV_ABI sceMsgDialogTerminate(void) {
    return ps4::guest_call<&md::sceMsgDialogTerminate>("sceMsgDialogTerminate");
}
PS4_REGISTER_NID("ePw-kqZmelo", "sceMsgDialogTerminate", sceMsgDialogTerminate);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceMsgDialog)
