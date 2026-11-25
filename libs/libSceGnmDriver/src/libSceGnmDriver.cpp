// libSceGnmDriver: hand-written functions. Generated stubs live in libSceGnmDriver_stubs.gen.cpp.

#include "ps4/libSceGnmDriver.h"

#include <atomic>

// ---- Native implementations -------------------------------------------------
namespace {
std::atomic<uint64_t> g_submit_done_calls{0};
}  // namespace

namespace ps4::libSceGnmDriver {

int32_t sceGnmSubmitCommandBuffers(uint32_t, void*[], uint32_t*, void*[], uint32_t*) {
    PS4_UNIMPLEMENTED("libSceGnmDriver", "sceGnmSubmitCommandBuffers", "zwY0YV91TTI");
}

int32_t sceGnmSubmitAndFlipCommandBuffers(uint32_t, void*[], uint32_t*, void*[], uint32_t*, uint32_t,
                                          uint32_t, uint32_t, int64_t) {
    PS4_UNIMPLEMENTED("libSceGnmDriver", "sceGnmSubmitAndFlipCommandBuffers", "xbxNatawohc");
}

int32_t sceGnmSubmitDone() {
    // The title tells the system it finished submitting for this frame, so the system may
    // suspend the GPU. Nothing here suspends; the call is counted for frame pacing and tests.
    g_submit_done_calls.fetch_add(1, std::memory_order_relaxed);
    return PS4_OK;
}

uint64_t submit_done_calls() { return g_submit_done_calls.load(std::memory_order_relaxed); }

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
PS4_REGISTER_STUB("zwY0YV91TTI", "sceGnmSubmitCommandBuffers", sceGnmSubmitCommandBuffers);

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitAndFlipCommandBuffers(
    uint32_t count, void* dcb_gpu_addrs[], uint32_t* dcb_sizes_in_bytes, void* ccb_gpu_addrs[],
    uint32_t* ccb_sizes_in_bytes, uint32_t video_out_handle, uint32_t display_buffer_index,
    uint32_t flip_mode, int64_t flip_arg) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmSubmitAndFlipCommandBuffers>(
        "sceGnmSubmitAndFlipCommandBuffers", count, dcb_gpu_addrs, dcb_sizes_in_bytes, ccb_gpu_addrs,
        ccb_sizes_in_bytes, video_out_handle, display_buffer_index, flip_mode, flip_arg);
}
PS4_REGISTER_STUB("xbxNatawohc", "sceGnmSubmitAndFlipCommandBuffers", sceGnmSubmitAndFlipCommandBuffers);

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitDone(void) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmSubmitDone>("sceGnmSubmitDone");
}
PS4_REGISTER_NID("yvZ73uQUqrk", "sceGnmSubmitDone", sceGnmSubmitDone);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceGnmDriver)
