// libScePad: hand-written functions. Generated stubs live in libScePad_stubs.gen.cpp.

#include "ps4/libScePad.h"

// ---- Native implementations -------------------------------------------------
namespace ps4::libScePad {

int32_t scePadInit() {
    PS4_UNIMPLEMENTED("libScePad", "scePadInit", "hv1luiJrqQM");
}

int32_t scePadOpen(int32_t, int32_t, int32_t, const void*) {
    PS4_UNIMPLEMENTED("libScePad", "scePadOpen", "xk0AcarP3V4");
}

int32_t scePadReadState(int32_t, void*) {
    PS4_UNIMPLEMENTED("libScePad", "scePadReadState", "YndgXqQVV7c");
}

}  // namespace ps4::libScePad

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI scePadInit(void) {
    return ps4::guest_call<&ps4::libScePad::scePadInit>("scePadInit");
}
PS4_REGISTER_STUB("hv1luiJrqQM", "scePadInit", scePadInit);

PS4_API int32_t PS4_SYSV_ABI scePadOpen(int32_t user_id, int32_t type, int32_t index, const void* param) {
    return ps4::guest_call<&ps4::libScePad::scePadOpen>("scePadOpen", user_id, type, index, param);
}
PS4_REGISTER_STUB("xk0AcarP3V4", "scePadOpen", scePadOpen);

PS4_API int32_t PS4_SYSV_ABI scePadReadState(int32_t handle, void* data) {
    return ps4::guest_call<&ps4::libScePad::scePadReadState>("scePadReadState", handle, data);
}
PS4_REGISTER_STUB("YndgXqQVV7c", "scePadReadState", scePadReadState);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libScePad)
