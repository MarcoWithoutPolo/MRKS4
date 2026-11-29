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
/// The same for the NP libraries' own callbacks (God of War's NpToolkit2 polls it next to
/// sceNpCheckCallback): nothing ever changes offline.
PS4_API int32_t sceNpCheckCallbackForLib();
/// Older forms, and NpToolkit's own state callback: registered like the A forms, never called.
PS4_API int32_t sceNpRegisterStateCallback(NpCallback callback, void* arg);
PS4_API int32_t sceNpRegisterGamePresenceCallback(NpCallback callback, void* arg);
PS4_API int32_t sceNpRegisterStateCallbackForToolkit(NpCallback callback, void* arg);
inline constexpr int32_t kErrorCallbackNotRegistered = static_cast<int32_t>(0x80550009u);  // SCE_NP_ERROR_CALLBACK_NOT_REGISTERED
/// Removes a registered callback; kErrorCallbackNotRegistered for an unknown id.
PS4_API int32_t sceNpUnregisterStateCallback(int32_t callback_id);
PS4_API int32_t sceNpUnregisterStateCallbackForToolkit(int32_t callback_id);

// ---- Requests: local objects ----
inline constexpr int32_t kErrorAborted = static_cast<int32_t>(0x80550012u);          // SCE_NP_ERROR_ABORTED
inline constexpr int32_t kErrorRequestNotFound = static_cast<int32_t>(0x80550014u);  // SCE_NP_ERROR_REQUEST_NOT_FOUND
/// A new request: its id (> 0).
PS4_API int32_t sceNpCreateRequest();
/// kErrorRequestNotFound for an unknown id.
PS4_API int32_t sceNpDeleteRequest(int32_t request_id);
/// Marks the request aborted: later checks on it answer kErrorAborted.
PS4_API int32_t sceNpAbortRequest(int32_t request_id);
/// Records the request's network time-outs; no connection is ever made.
PS4_API int32_t sceNpSetTimeout(int32_t request_id, int32_t resolve_timeout, int32_t resolve_retry,
                                int32_t connect_timeout, int32_t send_timeout, int32_t receive_timeout);
PS4_API std::size_t live_requests();

/// PSN availability for a user (God of War: edi = request, esi = user id): the request checks,
/// then kErrorNotSignedUp for the logged-in user and kErrorUserNotFound for any other id.
PS4_API int32_t sceNpCheckNpAvailabilityA(int32_t request_id, int32_t user_id);
/// Older form naming the user by online id: no local user has one, so kErrorUserNotFound
/// (kErrorInvalidArgument for NULL).
PS4_API int32_t sceNpCheckNpAvailability(int32_t request_id, const NpOnlineId* online_id);
/// SceNpCheckPlusParameter as God of War fills it (user id at 8, the feature mask at 16).
struct CheckPlusParameter {
    uint64_t size;
    int32_t user_id;
    uint8_t padding[4];
    uint64_t features;
};
/// PlayStation Plus check: the request checks, kErrorInvalidArgument for NULL, then the user's
/// account answer (kErrorNotSignedUp / kErrorUserNotFound). The result is never written.
PS4_API int32_t sceNpCheckPlus(int32_t request_id, const CheckPlusParameter* param, void* result);

// ---- Account queries: the user has no PSN account ----
/// For a user id: kErrorInvalidArgument for a NULL output, kErrorNotSignedUp for the logged-in
/// user, kErrorUserNotFound for any other id. Outputs are never written.
PS4_API int32_t sceNpGetAccountIdA(int32_t user_id, uint64_t* account_id);
PS4_API int32_t sceNpGetAccountCountryA(int32_t user_id, void* country);
PS4_API int32_t sceNpGetAccountDateOfBirthA(int32_t user_id, void* date_of_birth);
PS4_API int32_t sceNpGetAccountLanguageA(int32_t user_id, void* language);
PS4_API int32_t sceNpGetGamePresenceStatusA(int32_t user_id, int32_t* status);
PS4_API int32_t sceNpGetNpId(int32_t user_id, void* np_id);
/// For an online id: no local user has one, so kErrorUserNotFound (kErrorInvalidArgument for
/// NULL arguments).
PS4_API int32_t sceNpGetAccountId(const NpOnlineId* online_id, uint64_t* account_id);
PS4_API int32_t sceNpGetAccountCountry(const NpOnlineId* online_id, void* country);
PS4_API int32_t sceNpGetAccountDateOfBirth(const NpOnlineId* online_id, void* date_of_birth);
PS4_API int32_t sceNpGetAccountLanguage(const NpOnlineId* online_id, void* language);
PS4_API int32_t sceNpGetGamePresenceStatus(const NpOnlineId* online_id, int32_t* status);
/// No local user has a PSN account id: kErrorUserNotFound (kErrorInvalidArgument for NULL).
PS4_API int32_t sceNpGetUserIdByAccountId(uint64_t account_id, int32_t* user_id);

// ---- In-game messages ----
inline constexpr int32_t kErrorIgmInvalidArgument = static_cast<int32_t>(0x80552B02u);     // SCE_NP_IN_GAME_MESSAGE_ERROR_INVALID_ARGUMENT
inline constexpr int32_t kErrorIgmLibContextNotFound = static_cast<int32_t>(0x80552B03u);  // SCE_NP_IN_GAME_MESSAGE_ERROR_LIB_CONTEXT_NOT_FOUND
inline constexpr int32_t kErrorIgmNotSignedIn = static_cast<int32_t>(0x80552B04u);         // SCE_NP_IN_GAME_MESSAGE_ERROR_NOT_SIGNED_IN
inline constexpr int32_t kErrorIgmHandleNotFound = static_cast<int32_t>(0x80552B05u);      // SCE_NP_IN_GAME_MESSAGE_ERROR_HANDLE_NOT_FOUND
/// A library context with a `pool_size` byte pool (God of War: rdi = pool size, rsi = NULL):
/// its id (> 0). Pool size recorded.
PS4_API int32_t sceNpInGameMessageInitialize(uint64_t pool_size, const void* option);
/// kErrorIgmLibContextNotFound for an unknown id.
PS4_API int32_t sceNpInGameMessageTerminate(int32_t lib_context_id);
/// The pool size recorded for a live library context, or -1.
PS4_API int64_t in_game_message_pool_size(int32_t lib_context_id);
/// Handles on a library context (to abort blocking calls): ids > 0; kErrorIgmLibContextNotFound
/// / kErrorIgmHandleNotFound.
PS4_API int32_t sceNpInGameMessageCreateHandle(int32_t lib_context_id);
PS4_API int32_t sceNpInGameMessageDeleteHandle(int32_t lib_context_id, int32_t handle_id);
PS4_API int32_t sceNpInGameMessageAbortHandle(int32_t lib_context_id, int32_t handle_id);
/// Registers the receive callback (God of War: context, handle, NULL, callback, NULL). Recorded
/// and never called: no message can arrive without a PSN account. kErrorIgmLibContextNotFound /
/// kErrorIgmHandleNotFound, kErrorIgmInvalidArgument for a NULL callback.
PS4_API int32_t sceNpInGameMessagePrepareA(int32_t lib_context_id, int32_t handle_id, const void* reserved,
                                           NpCallback callback, void* arg);
/// Sending needs the user signed in: kErrorIgmLibContextNotFound, else kErrorIgmNotSignedIn.
PS4_API int32_t sceNpInGameMessageSendDataA(int32_t lib_context_id);
/// Pool statistics: kErrorIgmLibContextNotFound / kErrorIgmInvalidArgument; for a live context it
/// fails loudly (the statistics layout is not documented).
PS4_API int32_t sceNpInGameMessageGetMemoryPoolStatistics(int32_t lib_context_id, void* stats);

}  // namespace ps4::libSceNpManager

PS4_DECLARE_NID_TABLE(libSceNpManager);
