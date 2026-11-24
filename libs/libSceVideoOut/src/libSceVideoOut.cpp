// libSceVideoOut: hand-written functions. Generated stubs live in libSceVideoOut_stubs.gen.cpp.

#include "ps4/libSceVideoOut.h"

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceVideoOut {

int32_t sceVideoOutOpen(int32_t, int32_t, int32_t, const void*) {
    PS4_UNIMPLEMENTED("libSceVideoOut", "sceVideoOutOpen", "Up36PTk687E");
}

int32_t sceVideoOutClose(int32_t) {
    PS4_UNIMPLEMENTED("libSceVideoOut", "sceVideoOutClose", "uquVH4-Du78");
}

int32_t sceVideoOutRegisterBuffers(int32_t, int32_t, void* const*, int32_t, const void*) {
    PS4_UNIMPLEMENTED("libSceVideoOut", "sceVideoOutRegisterBuffers", "w3BY+tAEiQY");
}

int32_t sceVideoOutSubmitFlip(int32_t, int32_t, uint32_t, int64_t) {
    PS4_UNIMPLEMENTED("libSceVideoOut", "sceVideoOutSubmitFlip", "U46NwOiJpys");
}

}  // namespace ps4::libSceVideoOut

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index,
                                             const void* param) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutOpen>("sceVideoOutOpen", user_id, bus_type,
                                                                  index, param);
}
PS4_REGISTER_STUB("Up36PTk687E", "sceVideoOutOpen", sceVideoOutOpen);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutClose(int32_t handle) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutClose>("sceVideoOutClose", handle);
}
PS4_REGISTER_STUB("uquVH4-Du78", "sceVideoOutClose", sceVideoOutClose);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutRegisterBuffers(int32_t handle, int32_t start_index,
                                                        void* const* addresses, int32_t buffer_count,
                                                        const void* attribute) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutRegisterBuffers>(
        "sceVideoOutRegisterBuffers", handle, start_index, addresses, buffer_count, attribute);
}
PS4_REGISTER_STUB("w3BY+tAEiQY", "sceVideoOutRegisterBuffers", sceVideoOutRegisterBuffers);

PS4_API int32_t PS4_SYSV_ABI sceVideoOutSubmitFlip(int32_t handle, int32_t buffer_index,
                                                   uint32_t flip_mode, int64_t flip_arg) {
    return ps4::guest_call<&ps4::libSceVideoOut::sceVideoOutSubmitFlip>(
        "sceVideoOutSubmitFlip", handle, buffer_index, flip_mode, flip_arg);
}
PS4_REGISTER_STUB("U46NwOiJpys", "sceVideoOutSubmitFlip", sceVideoOutSubmitFlip);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceVideoOut)
