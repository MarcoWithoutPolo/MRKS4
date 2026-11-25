// libSceAudioOut: hand-written functions. Generated stubs live in libSceAudioOut_stubs.gen.cpp.

#include "ps4/libSceAudioOut.h"

#include <atomic>

namespace {
std::atomic<bool> g_initialized{false};
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceAudioOut {

int32_t sceAudioOutInit() {
    if (g_initialized.exchange(true)) return kErrorAlreadyInit;
    return PS4_OK;
}

bool is_initialized() { return g_initialized; }

int32_t sceAudioOutOpen(int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t) {
    PS4_UNIMPLEMENTED("libSceAudioOut", "sceAudioOutOpen", "ekNvsT22rsY");
}

int32_t sceAudioOutOutput(int32_t, const void*) {
    PS4_UNIMPLEMENTED("libSceAudioOut", "sceAudioOutOutput", "QOQtbeDqsT4");
}

}  // namespace ps4::libSceAudioOut

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAudioOutInit(void) {
    return ps4::guest_call<&ps4::libSceAudioOut::sceAudioOutInit>("sceAudioOutInit");
}
PS4_REGISTER_NID("JfEPXVxhFqA", "sceAudioOutInit", sceAudioOutInit);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index,
                                             uint32_t length, uint32_t frequency, uint32_t param) {
    return ps4::guest_call<&ps4::libSceAudioOut::sceAudioOutOpen>("sceAudioOutOpen", user_id, type,
                                                                   index, length, frequency, param);
}
PS4_REGISTER_STUB("ekNvsT22rsY", "sceAudioOutOpen", sceAudioOutOpen);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutOutput(int32_t handle, const void* samples) {
    return ps4::guest_call<&ps4::libSceAudioOut::sceAudioOutOutput>("sceAudioOutOutput", handle,
                                                                     samples);
}
PS4_REGISTER_STUB("QOQtbeDqsT4", "sceAudioOutOutput", sceAudioOutOutput);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAudioOut)
