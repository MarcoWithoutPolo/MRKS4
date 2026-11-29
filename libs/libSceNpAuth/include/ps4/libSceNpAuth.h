#pragma once
// libSceNpAuth — clean-room native replacement for NP authorisation (PSN authorization codes and
// ID tokens for game servers).
//
// Requests are local objects and work: create, abort, time-outs, delete. Asking PSN for a code or
// token needs the user's PSN account, and the local user has none (owner decision,
// docs/np_offline.md): SCE_NP_ERROR_NOT_SIGNED_UP for the logged-in user, USER_NOT_FOUND for any
// other id. libSceNpAuth's own error range has no sign-in code, so the shared NP one is used.
// Nothing is ever sent to a server; the outputs are never written.

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpAuth {

inline constexpr int32_t kErrorUserNotFound = static_cast<int32_t>(0x80550007u);     // SCE_NP_ERROR_USER_NOT_FOUND
inline constexpr int32_t kErrorNotSignedUp = static_cast<int32_t>(0x8055000Au);      // SCE_NP_ERROR_NOT_SIGNED_UP
inline constexpr int32_t kErrorInvalidArgument = static_cast<int32_t>(0x80550301u);  // SCE_NP_AUTH_ERROR_INVALID_ARGUMENT
inline constexpr int32_t kErrorInvalidSize = static_cast<int32_t>(0x80550302u);      // SCE_NP_AUTH_ERROR_INVALID_SIZE
inline constexpr int32_t kErrorAborted = static_cast<int32_t>(0x80550304u);          // SCE_NP_AUTH_ERROR_ABORTED
inline constexpr int32_t kErrorRequestNotFound = static_cast<int32_t>(0x80550306u);  // SCE_NP_AUTH_ERROR_REQUEST_NOT_FOUND

/// A new synchronous request: its id (> 0).
PS4_API int32_t sceNpAuthCreateRequest();
/// kErrorRequestNotFound for an id that was never created or is already deleted.
PS4_API int32_t sceNpAuthDeleteRequest(int32_t request_id);
/// Marks the request aborted: later code / token calls on it answer kErrorAborted.
PS4_API int32_t sceNpAuthAbortRequest(int32_t request_id);
/// Records the request's network time-outs; no connection is ever made.
PS4_API int32_t sceNpAuthSetTimeout(int32_t request_id, int32_t resolve_timeout, int32_t resolve_retry,
                                    int32_t connect_timeout, int32_t send_timeout, int32_t receive_timeout);
struct Timeouts {
    int32_t resolve, resolve_retry, connect, send, receive;
};
/// The time-outs recorded for a live request (all zero if none were set); false if no such request.
PS4_API bool request_timeouts(int32_t request_id, Timeouts* out);
PS4_API std::size_t live_requests();

/// Parameters of the code / token calls (layout from God of War's NpToolkit2: it sets size to
/// 0x20 / 0x28, the user id at 8, then the client id, client secret and scope pointers).
struct GetAuthorizationCodeParameterA {
    uint64_t size;  // 0x20
    int32_t user_id;
    uint8_t padding[4];
    const void* client_id;
    const char* scope;
};
static_assert(sizeof(GetAuthorizationCodeParameterA) == 0x20);
struct GetIdTokenParameterA {
    uint64_t size;  // 0x28
    int32_t user_id;
    uint8_t padding[4];
    const void* client_id;
    const void* client_secret;
    const char* scope;
};
static_assert(sizeof(GetIdTokenParameterA) == 0x28);

/// Authorization code for a game server: kErrorRequestNotFound / kErrorAborted for the request,
/// kErrorInvalidArgument for a NULL parameter or output, kErrorInvalidSize for a wrong size, then
/// kErrorNotSignedUp for the logged-in user (no PSN account) and kErrorUserNotFound otherwise.
PS4_API int32_t sceNpAuthGetAuthorizationCodeA(int32_t request_id, const GetAuthorizationCodeParameterA* param,
                                               void* auth_code, int32_t* issuer_id);
/// ID token: the same answers.
PS4_API int32_t sceNpAuthGetIdTokenA(int32_t request_id, const GetIdTokenParameterA* param, void* id_token);
/// Older form for the signed-in user, named by its SceNpId: nobody is signed in, so
/// kErrorNotSignedUp (after the request and NULL checks).
PS4_API int32_t sceNpAuthGetAuthorizationCode(int32_t request_id, const void* np_id);

}  // namespace ps4::libSceNpAuth

PS4_DECLARE_NID_TABLE(libSceNpAuth);
