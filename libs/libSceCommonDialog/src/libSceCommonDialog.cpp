// libSceCommonDialog: hand-written functions. Generated stubs live in libSceCommonDialog_stubs.gen.cpp.

#include "ps4/libSceCommonDialog.h"

#include <atomic>
#include <stdexcept>

namespace {
std::atomic<bool> g_initialized{false};
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceCommonDialog {

int32_t sceCommonDialogInitialize() {
    bool expected = false;
    if (!g_initialized.compare_exchange_strong(expected, true)) {
        throw std::runtime_error("sceCommonDialogInitialize called twice (error code not modelled)");
    }
    return PS4_OK;
}

bool initialized() { return g_initialized.load(); }

}  // namespace ps4::libSceCommonDialog

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceCommonDialogInitialize(void) {
    return ps4::guest_call<&ps4::libSceCommonDialog::sceCommonDialogInitialize>("sceCommonDialogInitialize");
}
PS4_REGISTER_NID("uoUpLGNkygk", "sceCommonDialogInitialize", sceCommonDialogInitialize);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceCommonDialog)
