#pragma once
// libSceGnmDriver — clean-room native replacement (GPU command submission).
// Command buffers will be decoded (PM4) and GCN shaders translated to SPIR-V for Vulkan.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceGnmDriver {

PS4_API int32_t sceGnmSubmitCommandBuffers(uint32_t count, void* dcb_gpu_addrs[],
                                           uint32_t* dcb_sizes_in_bytes, void* ccb_gpu_addrs[],
                                           uint32_t* ccb_sizes_in_bytes);
PS4_API int32_t sceGnmSubmitAndFlipCommandBuffers(uint32_t count, void* dcb_gpu_addrs[],
                                                  uint32_t* dcb_sizes_in_bytes, void* ccb_gpu_addrs[],
                                                  uint32_t* ccb_sizes_in_bytes, uint32_t video_out_handle,
                                                  uint32_t display_buffer_index, uint32_t flip_mode,
                                                  int64_t flip_arg);
PS4_API int32_t sceGnmSubmitDone();

}  // namespace ps4::libSceGnmDriver

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitCommandBuffers(uint32_t count, void* dcb_gpu_addrs[],
                                                        uint32_t* dcb_sizes_in_bytes,
                                                        void* ccb_gpu_addrs[],
                                                        uint32_t* ccb_sizes_in_bytes);
PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitAndFlipCommandBuffers(
    uint32_t count, void* dcb_gpu_addrs[], uint32_t* dcb_sizes_in_bytes, void* ccb_gpu_addrs[],
    uint32_t* ccb_sizes_in_bytes, uint32_t video_out_handle, uint32_t display_buffer_index,
    uint32_t flip_mode, int64_t flip_arg);
PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitDone(void);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceGnmDriver);
