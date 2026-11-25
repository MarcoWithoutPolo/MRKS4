#pragma once
// libSceVideoOut — clean-room native replacement (display output, flips, vblank).
//
// The title's main video output is a host window drawn with Vulkan (src/presenter.cpp): the
// Vulkan driver is loaded at run time. With PS4RL_HEADLESS=1 in the environment no window is
// created (tests, machines without a GPU); the API still behaves the same.
// Constants, structures and error codes are SCE_VIDEO_OUT_* facts.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceVideoOut {

inline constexpr int32_t kUserMain = 0xFF;  // SCE_VIDEO_OUT_USER_MAIN (the system user)
inline constexpr int32_t kBusMain = 0;      // SCE_VIDEO_OUT_BUS_TYPE_MAIN
inline constexpr int32_t kErrorInvalidValue = static_cast<int32_t>(0x80290001u);
inline constexpr int32_t kErrorInvalidAddress = static_cast<int32_t>(0x80290002u);
inline constexpr int32_t kErrorResourceBusy = static_cast<int32_t>(0x80290009u);
inline constexpr int32_t kErrorInvalidHandle = static_cast<int32_t>(0x8029000Bu);
inline constexpr int32_t kMainHandle = 1;  // the one port a title can open
inline constexpr uint32_t kWindowWidth = 1280, kWindowHeight = 720;

/// Opens the main output (user kUserMain, bus kBusMain, index 0, NULL param): returns the
/// port handle, or kErrorResourceBusy if it is open, kErrorInvalidValue for other users /
/// indexes / params. Other buses (social / live streaming) throw: not modelled. Opens the
/// window and shows a black frame (unless headless).
PS4_API int32_t sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index, const void* param);
/// Closes the port (and its window). kErrorInvalidHandle for anything but an open port.
PS4_API int32_t sceVideoOutClose(int32_t handle);
/// Device capability flags (`size` bytes, at least 8; titles pass 8). The window is a plain
/// SDR display without the HDR / stereo-3D style features these flags announce: all zero.
PS4_API int32_t sceVideoOutGetDeviceCapabilityInfo_(int32_t handle, void* info, uint64_t size);
/// Frames the port's window has shown so far (0 when headless or not open).
PS4_API uint64_t frames_presented(int32_t handle);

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
