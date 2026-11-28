#pragma once
// libSceNpManager — clean-room native replacement for the PlayStation Network manager.
//
// A relinked title runs without PSN. Functions are added as titles reach them; layouts come
// from how titles call them.

#include <cstddef>
#include <cstdint>
#include <string>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpManager {

/// The title's PSN title ID ("CUSA12345_00": 12 characters, NUL, padding).
struct NpTitleId {
    char id[13];
    uint8_t padding[3];
};
static_assert(sizeof(NpTitleId) == 16);
/// The title's PSN secret (opaque).
struct NpTitleSecret {
    uint8_t data[128];
};

/// Records the title's PSN identity (nothing is sent anywhere). Throws on null arguments
/// or an unterminated ID.
PS4_API int32_t sceNpSetNpTitleId(const NpTitleId* title_id, const NpTitleSecret* secret);
/// The ID recorded by sceNpSetNpTitleId ("" before).
PS4_API std::string np_title_id();

/// SceNpContentRestriction (24 bytes, layout from the test title's call): the title's default
/// age rating and a list of per-country ratings (layout not modelled: only counted).
struct ContentRestriction {
    uint64_t size;
    int8_t default_age;
    uint8_t padding[3];
    int32_t country_count;
    const void* countries;
};
static_assert(sizeof(ContentRestriction) == 24);
/// Records the title's age ratings (PSN content checks; nothing is checked offline). Throws
/// for NULL, a size other than 24 or a country count without a list.
PS4_API int32_t sceNpSetContentRestriction(const ContentRestriction* restriction);
/// The default age rating recorded (-1 before).
PS4_API int32_t content_default_age();

/// The local user has no PSN account (owner decision; docs/np_offline.md lists the error codes
/// and their source).
inline constexpr int32_t kErrorInvalidArgument = static_cast<int32_t>(0x80550003u);  // SCE_NP_ERROR_INVALID_ARGUMENT
inline constexpr int32_t kErrorUserNotFound = static_cast<int32_t>(0x80550007u);     // SCE_NP_ERROR_USER_NOT_FOUND
inline constexpr int32_t kErrorNotSignedUp = static_cast<int32_t>(0x8055000Au);      // SCE_NP_ERROR_NOT_SIGNED_UP

/// SceNpOnlineId: the PSN user name (up to 16 characters), its terminator, padding.
struct NpOnlineId {
    char data[16];
    char term;
    uint8_t reserved[3];
};
static_assert(sizeof(NpOnlineId) == 20);
/// The local user has no PSN account, so there is no online ID: kErrorNotSignedUp for the
/// logged-in user, kErrorUserNotFound for any other id, kErrorInvalidArgument for a NULL
/// output. The output is never written.
PS4_API int32_t sceNpGetOnlineId(int32_t user_id, NpOnlineId* online_id);

/// SceNpState: titles treat kStateSignedIn as "online".
inline constexpr int32_t kStateUnknown = 0, kStateSignedOut = 1, kStateSignedIn = 2;
/// PSN sign-in state of a user: always kStateSignedOut (relinked titles are offline). Throws
/// for a user that is not logged in or a NULL output.
PS4_API int32_t sceNpGetState(int32_t user_id, int32_t* state);

/// Callbacks for sign-in state and game presence changes (guest code, System V ABI). The
/// state never changes offline, so they are never called. Each returns an id (> 0).
using NpCallback = void*;
PS4_API int32_t sceNpRegisterStateCallbackA(NpCallback callback, void* arg);
PS4_API int32_t sceNpRegisterGamePresenceCallbackA(NpCallback callback, void* arg);
PS4_API std::size_t registered_callbacks();
/// Delivers pending callback events (titles poll it every frame). Offline the sign-in state
/// and game presence never change, so there is never an event to deliver.
PS4_API int32_t sceNpCheckCallback();

}  // namespace ps4::libSceNpManager

PS4_DECLARE_NID_TABLE(libSceNpManager);
