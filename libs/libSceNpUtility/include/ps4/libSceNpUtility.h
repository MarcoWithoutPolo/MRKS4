#pragma once
// libSceNpUtility — clean-room native replacement for NP utilities (word filter, bandwidth test
// and online-ID lookup on PSN).
//
// The local user has no PSN account (owner decision, docs/np_offline.md). The word filter and
// the lookup need a title context for the signed-in user, which cannot be created:
// SCE_NP_ERROR_NOT_SIGNED_UP for the logged-in user, USER_NOT_FOUND for any other id (the
// library's own error range has no sign-in code). Requests on a title context stay loud: none
// can exist, but the library's range documents no "invalid id" code to answer with.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpUtility {

inline constexpr int32_t kErrorUserNotFound = static_cast<int32_t>(0x80550007u);  // SCE_NP_ERROR_USER_NOT_FOUND
inline constexpr int32_t kErrorNotSignedUp = static_cast<int32_t>(0x8055000Au);   // SCE_NP_ERROR_NOT_SIGNED_UP

/// Word-filter title context for `user_id` (God of War's NpToolkit2 passes only the user id, in
/// edi, and treats a result <= 0 as failure): kErrorNotSignedUp for the logged-in user,
/// kErrorUserNotFound for any other id.
PS4_API int32_t sceNpWordFilterCreateTitleCtxA(int32_t user_id);
/// Older forms for the signed-in user, named by its SceNpId (after the title's communication
/// id): nobody is signed in, so kErrorNotSignedUp.
PS4_API int32_t sceNpWordFilterCreateTitleCtx();
PS4_API int32_t sceNpLookupCreateTitleCtx();

}  // namespace ps4::libSceNpUtility

PS4_DECLARE_NID_TABLE(libSceNpUtility);
