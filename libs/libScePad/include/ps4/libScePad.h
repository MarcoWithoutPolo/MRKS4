#pragma once
// libScePad — clean-room native replacement (controller input).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libScePad {

PS4_API int32_t scePadInit();
PS4_API int32_t scePadOpen(int32_t user_id, int32_t type, int32_t index, const void* param);
PS4_API int32_t scePadReadState(int32_t handle, void* data);

}  // namespace ps4::libScePad

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI scePadInit(void);
PS4_API int32_t PS4_SYSV_ABI scePadOpen(int32_t user_id, int32_t type, int32_t index, const void* param);
PS4_API int32_t PS4_SYSV_ABI scePadReadState(int32_t handle, void* data);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libScePad);
