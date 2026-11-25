// libSceNet: hand-written functions. Generated stubs live in libSceNet_stubs.gen.cpp.

#include "ps4/libSceNet.h"

#include <atomic>
#include <stdexcept>

namespace {
std::atomic<bool> g_initialized{false};
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNet {

int32_t sceNetInit() {
    if (g_initialized.exchange(true)) throw std::runtime_error("sceNetInit: the network library is already running");
    return PS4_OK;
}

int32_t sceNetTerm() {
    if (!g_initialized.exchange(false)) throw std::runtime_error("sceNetTerm: the network library is not running");
    return PS4_OK;
}

bool is_initialized() { return g_initialized; }

}  // namespace ps4::libSceNet

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNetInit(void) {
    return ps4::guest_call<&ps4::libSceNet::sceNetInit>("sceNetInit");
}
PS4_REGISTER_NID("Nlev7Lg8k3A", "sceNetInit", sceNetInit);

PS4_API int32_t PS4_SYSV_ABI sceNetTerm(void) {
    return ps4::guest_call<&ps4::libSceNet::sceNetTerm>("sceNetTerm");
}
PS4_REGISTER_NID("cTGkc6-TBlI", "sceNetTerm", sceNetTerm);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNet)
