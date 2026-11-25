#pragma once
// libSceAppContentUtil — clean-room native replacement for the app-content module (exports
// the library libSceAppContent): boot parameters, app params, temporary data and add-on
// content (DLC) of the running title.

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceAppContentUtil {

/// Initialization parameters; titles pass zeros (32 bytes, layout taken from callers).
struct InitParam {
    uint8_t reserved[32];
};
static_assert(sizeof(InitParam) == 32);

/// Filled by sceAppContentInitialize (40 bytes, layout taken from callers).
struct BootParam {
    uint8_t reserved1[4];
    uint32_t attr;  ///< boot attribute flags; 0 = a normal boot
    uint8_t reserved2[32];
};
static_assert(sizeof(BootParam) == 40 && offsetof(BootParam, attr) == 4);

/// Starts the app-content service and reports how the title was booted (a normal boot:
/// attr 0). Calling it again is harmless and succeeds again. Throws on null arguments.
PS4_API int32_t sceAppContentInitialize(const InitParam* init, BootParam* boot);
/// True once sceAppContentInitialize succeeded (other functions require it).
PS4_API bool initialized();

}  // namespace ps4::libSceAppContentUtil

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAppContentInitialize(const ps4::libSceAppContentUtil::InitParam* init,
                                                     ps4::libSceAppContentUtil::BootParam* boot);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceAppContentUtil);
