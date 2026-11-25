#pragma once
// libScePad — clean-room native replacement (controller input).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libScePad {

// SCE_PAD_ERROR_* values.
inline constexpr int32_t kErrorInvalidHandle = static_cast<int32_t>(0x80920003u);
inline constexpr int32_t kErrorAlreadyOpened = static_cast<int32_t>(0x80920004u);
inline constexpr int32_t kErrorNotInitialized = static_cast<int32_t>(0x80920005u);
inline constexpr int32_t kPortTypeStandard = 0;  // SCE_PAD_PORT_TYPE_STANDARD

/// Initializes the library (calling it again is harmless).
PS4_API int32_t scePadInit();
/// Opens the standard controller port of the logged-in user (index 0, NULL param) and returns
/// its handle (> 0). kErrorNotInitialized before scePadInit, kErrorAlreadyOpened for a port
/// that is open. Other users, port types, indexes or a param throw: not modelled.
PS4_API int32_t scePadOpen(int32_t user_id, int32_t type, int32_t index, const void* param);
/// Closes a port. kErrorInvalidHandle for anything but an open port's handle.
PS4_API int32_t scePadClose(int32_t handle);

/// ScePadLightBarParam / colour of the DualShock 4 light bar: red, green, blue, reserved.
struct PadColor {
    uint8_t r, g, b, reserved;
};
/// Sets the port's light bar colour. Host controllers have no light bar; the colour is kept
/// with the port (pad_light_bar) for a backend that has one. kErrorInvalidHandle; NULL throws.
PS4_API int32_t scePadSetLightBar(int32_t handle, const PadColor* color);
/// The port's light bar colour (all zero before it is set or for a closed port).
PS4_API PadColor pad_light_bar(int32_t handle);
PS4_API int32_t scePadReadState(int32_t handle, void* data);

}  // namespace ps4::libScePad

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI scePadInit(void);
PS4_API int32_t PS4_SYSV_ABI scePadOpen(int32_t user_id, int32_t type, int32_t index, const void* param);
PS4_API int32_t PS4_SYSV_ABI scePadReadState(int32_t handle, void* data);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libScePad);
