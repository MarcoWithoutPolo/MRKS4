// libSceAppContentUtil: hand-written functions. Generated stubs live in
// libSceAppContentUtil_stubs.gen.cpp.

#include "ps4/libSceAppContentUtil.h"

#include <atomic>
#include <cstring>
#include <stdexcept>

namespace {

std::atomic<bool> g_initialized{false};

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceAppContentUtil {

int32_t sceAppContentInitialize(const InitParam* init, BootParam* boot) {
    if (init == nullptr || boot == nullptr) {
        throw std::invalid_argument("sceAppContentInitialize: null init or boot parameter");
    }
    std::memset(boot, 0, sizeof *boot);  // attr 0: a normal boot (no special boot reason)
    g_initialized.store(true);
    return PS4_OK;
}

bool initialized() { return g_initialized.load(); }

}  // namespace ps4::libSceAppContentUtil

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAppContentInitialize(const ps4::libSceAppContentUtil::InitParam* init,
                                                     ps4::libSceAppContentUtil::BootParam* boot) {
    return ps4::guest_call<&ps4::libSceAppContentUtil::sceAppContentInitialize>("sceAppContentInitialize", init,
                                                                                boot);
}
PS4_REGISTER_NID("R9lA82OraNs", "sceAppContentInitialize", sceAppContentInitialize);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAppContentUtil)
