// libSceGnmDriver: hand-written functions. Generated stubs live in libSceGnmDriver_stubs.gen.cpp.

#include "ps4/libSceGnmDriver.h"

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceGnmDriver {

int32_t sceGnmSubmitCommandBuffers(uint32_t, void*[], uint32_t*, void*[], uint32_t*) {
    PS4_UNIMPLEMENTED("libSceGnmDriver", "sceGnmSubmitCommandBuffers", PS4_NID_PENDING);
}

int32_t sceGnmSubmitAndFlipCommandBuffers(uint32_t, void*[], uint32_t*, void*[], uint32_t*, uint32_t,
                                          uint32_t, uint32_t, int64_t) {
    PS4_UNIMPLEMENTED("libSceGnmDriver", "sceGnmSubmitAndFlipCommandBuffers", PS4_NID_PENDING);
}

int32_t sceGnmSubmitDone() {
    PS4_UNIMPLEMENTED("libSceGnmDriver", "sceGnmSubmitDone", PS4_NID_PENDING);
}

}  // namespace ps4::libSceGnmDriver

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitCommandBuffers(uint32_t count, void* dcb_gpu_addrs[],
                                                        uint32_t* dcb_sizes_in_bytes,
                                                        void* ccb_gpu_addrs[],
                                                        uint32_t* ccb_sizes_in_bytes) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmSubmitCommandBuffers>(
        "sceGnmSubmitCommandBuffers", count, dcb_gpu_addrs, dcb_sizes_in_bytes, ccb_gpu_addrs,
        ccb_sizes_in_bytes);
}
PS4_REGISTER_STUB(PS4_NID_PENDING, "sceGnmSubmitCommandBuffers", sceGnmSubmitCommandBuffers);

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitAndFlipCommandBuffers(
    uint32_t count, void* dcb_gpu_addrs[], uint32_t* dcb_sizes_in_bytes, void* ccb_gpu_addrs[],
    uint32_t* ccb_sizes_in_bytes, uint32_t video_out_handle, uint32_t display_buffer_index,
    uint32_t flip_mode, int64_t flip_arg) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmSubmitAndFlipCommandBuffers>(
        "sceGnmSubmitAndFlipCommandBuffers", count, dcb_gpu_addrs, dcb_sizes_in_bytes, ccb_gpu_addrs,
        ccb_sizes_in_bytes, video_out_handle, display_buffer_index, flip_mode, flip_arg);
}
PS4_REGISTER_STUB(PS4_NID_PENDING, "sceGnmSubmitAndFlipCommandBuffers", sceGnmSubmitAndFlipCommandBuffers);

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitDone(void) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmSubmitDone>("sceGnmSubmitDone");
}
PS4_REGISTER_STUB(PS4_NID_PENDING, "sceGnmSubmitDone", sceGnmSubmitDone);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceGnmDriver)
