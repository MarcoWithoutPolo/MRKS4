// libSceAudioOut: hand-written functions. Generated stubs live in libSceAudioOut_stubs.gen.cpp.

#include "ps4/libSceAudioOut.h"

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceAudioOut {

int32_t sceAudioOutInit() {
    PS4_UNIMPLEMENTED("libSceAudioOut", "sceAudioOutInit", PS4_NID_PENDING);
}

int32_t sceAudioOutOpen(int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t) {
    PS4_UNIMPLEMENTED("libSceAudioOut", "sceAudioOutOpen", PS4_NID_PENDING);
}

int32_t sceAudioOutOutput(int32_t, const void*) {
    PS4_UNIMPLEMENTED("libSceAudioOut", "sceAudioOutOutput", PS4_NID_PENDING);
}

}  // namespace ps4::libSceAudioOut

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAudioOutInit(void) {
    return ps4::guest_call<&ps4::libSceAudioOut::sceAudioOutInit>("sceAudioOutInit");
}
PS4_REGISTER_STUB(PS4_NID_PENDING, "sceAudioOutInit", sceAudioOutInit);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index,
                                             uint32_t length, uint32_t frequency, uint32_t param) {
    return ps4::guest_call<&ps4::libSceAudioOut::sceAudioOutOpen>("sceAudioOutOpen", user_id, type,
                                                                   index, length, frequency, param);
}
PS4_REGISTER_STUB(PS4_NID_PENDING, "sceAudioOutOpen", sceAudioOutOpen);

PS4_API int32_t PS4_SYSV_ABI sceAudioOutOutput(int32_t handle, const void* samples) {
    return ps4::guest_call<&ps4::libSceAudioOut::sceAudioOutOutput>("sceAudioOutOutput", handle,
                                                                     samples);
}
PS4_REGISTER_STUB(PS4_NID_PENDING, "sceAudioOutOutput", sceAudioOutOutput);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAudioOut)
