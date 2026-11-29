#pragma once
// libSceSysmodule — clean-room native replacement (loading optional system modules by id).
//
// On a PS4 a title asks the system to load optional system modules (libSceNet, libSceSsl,
// ...) before calling into them. ps4-relinker binds every import at relink time: a module
// either has a native replacement DLL, which is already loaded with the executable, or its
// imports are loud PS4_UNIMPLEMENTED stubs that abort when called. Loading therefore only
// records which ids the title holds; calls into a module we do not replace still fail
// loudly at the call itself.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceSysmodule {

/// SCE_SYSMODULE_ERROR_UNLOADED (psdevwiki's error-code table).
inline constexpr int32_t kErrorUnloaded = static_cast<int32_t>(0x805A1001u);

/// Takes a reference on system module `id`. Returns PS4_OK.
PS4_API int32_t sceSysmoduleLoadModule(uint32_t id);
/// Drops a reference taken by sceSysmoduleLoadModule. Returns PS4_OK; throws if the title
/// unloads a module it never loaded (the PS4 error code for that is not documented here).
PS4_API int32_t sceSysmoduleUnloadModule(uint32_t id);
/// PS4_OK while the title holds a reference on `id`, otherwise kErrorUnloaded.
PS4_API int32_t sceSysmoduleIsLoaded(uint32_t id);
/// References currently held on `id` (diagnostics and tests).
PS4_API uint32_t load_count(uint32_t id);

}  // namespace ps4::libSceSysmodule

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceSysmoduleLoadModule(uint32_t id);
PS4_API int32_t PS4_SYSV_ABI sceSysmoduleUnloadModule(uint32_t id);
PS4_API int32_t PS4_SYSV_ABI sceSysmoduleIsLoaded(uint32_t id);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceSysmodule);
