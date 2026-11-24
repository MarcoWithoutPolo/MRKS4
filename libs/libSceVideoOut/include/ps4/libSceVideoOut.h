#pragma once
// libSceVideoOut — clean-room native replacement (display output, flips, vblank).
// Struct parameters are opaque (void*) until their layouts are documented in docs/.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceVideoOut {

PS4_API int32_t sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index, const void* param);
PS4_API int32_t sceVideoOutClose(int32_t handle);
PS4_API int32_t sceVideoOutRegisterBuffers(int32_t handle, int32_t start_index, void* const* addresses,
                                           int32_t buffer_count, const void* attribute);
PS4_API int32_t sceVideoOutSubmitFlip(int32_t handle, int32_t buffer_index, uint32_t flip_mode,
                                      int64_t flip_arg);

}  // namespace ps4::libSceVideoOut

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index,
                                             const void* param);
PS4_API int32_t PS4_SYSV_ABI sceVideoOutClose(int32_t handle);
PS4_API int32_t PS4_SYSV_ABI sceVideoOutRegisterBuffers(int32_t handle, int32_t start_index,
                                                        void* const* addresses, int32_t buffer_count,
                                                        const void* attribute);
PS4_API int32_t PS4_SYSV_ABI sceVideoOutSubmitFlip(int32_t handle, int32_t buffer_index,
                                                   uint32_t flip_mode, int64_t flip_arg);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceVideoOut);
