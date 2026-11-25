#pragma once
// libSceNpTrophy — clean-room native replacement (trophy handles, contexts, unlocks).
//
// Handles and contexts live in this process. A context belongs to one user and service
// label; titles use the logged-in user (libSceUserService::kUserId) and service label 0.
// Error codes of this library are not in our references except where noted, so invalid
// arguments fail loudly instead of returning a guessed code.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpTrophy {

/// Creates a request handle (1, 2, ...). Throws for a NULL out pointer.
PS4_API int32_t sceNpTrophyCreateHandle(int32_t* handle);
/// Destroys a handle. Throws for a handle that does not exist.
PS4_API int32_t sceNpTrophyDestroyHandle(int32_t handle);
/// Creates the trophy context of `user_id` / `service_label` (1, 2, ...). Throws for a NULL
/// out pointer, a user that is not logged in, options (not modelled) or a second context
/// for the same user and label.
PS4_API int32_t sceNpTrophyCreateContext(int32_t* context, int32_t user_id, uint32_t service_label,
                                         uint64_t options);
/// Destroys a context. Throws for a context that does not exist.
PS4_API int32_t sceNpTrophyDestroyContext(int32_t context);

}  // namespace ps4::libSceNpTrophy

PS4_DECLARE_NID_TABLE(libSceNpTrophy);
