#pragma once
// libSceAudioOut — clean-room native replacement (PCM output ports).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceAudioOut {

inline constexpr int32_t kErrorAlreadyInit = static_cast<int32_t>(0x8026000Eu);  // SCE_AUDIO_OUT_ERROR_ALREADY_INIT

/// Initializes the library once; a second call returns kErrorAlreadyInit.
PS4_API int32_t sceAudioOutInit();
PS4_API bool is_initialized();
PS4_API int32_t sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index, uint32_t length,
                                uint32_t frequency, uint32_t param);
PS4_API int32_t sceAudioOutOutput(int32_t handle, const void* samples);

}  // namespace ps4::libSceAudioOut

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAudioOutInit(void);
PS4_API int32_t PS4_SYSV_ABI sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index,
                                             uint32_t length, uint32_t frequency, uint32_t param);
PS4_API int32_t PS4_SYSV_ABI sceAudioOutOutput(int32_t handle, const void* samples);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceAudioOut);
