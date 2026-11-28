#pragma once
// libSceUserService — clean-room native replacement (local user accounts and login).
//
// A relinked title sees one local user, logged in before the title started (kUserId). There
// are no logins or logouts afterwards, so sceUserServiceGetEvent reports NO_EVENT. Error
// codes are the documented SCE_USER_SERVICE_ERROR_* values.

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceUserService {

inline constexpr int32_t kUserId = 1;           // the one logged-in user
inline constexpr int32_t kUserIdInvalid = -1;   // SCE_USER_SERVICE_USER_ID_INVALID
inline constexpr int kMaxLoginUsers = 4;        // SCE_USER_SERVICE_MAX_LOGIN_USERS
inline constexpr int32_t kErrorNotInitialized = static_cast<int32_t>(0x80960002u);
inline constexpr int32_t kErrorAlreadyInitialized = static_cast<int32_t>(0x80960003u);
inline constexpr int32_t kErrorInvalidArgument = static_cast<int32_t>(0x80960005u);
inline constexpr int32_t kErrorNoEvent = static_cast<int32_t>(0x80960007u);
inline constexpr int32_t kErrorNotLoggedIn = static_cast<int32_t>(0x80960009u);
inline constexpr int32_t kErrorBufferTooShort = static_cast<int32_t>(0x8096000Au);
inline constexpr size_t kMaxUserNameLength = 16;  // SCE_USER_SERVICE_MAX_USER_NAME_LENGTH
/// The logged-in user's name (a relinked title has no PS4 account to take one from).
inline constexpr const char* kUserName = "Player";
inline constexpr int32_t kEventLogin = 0;
inline constexpr int32_t kEventLogout = 1;

struct InitializeParams {
    uint32_t priority;  ///< of the service's internal thread (not used here)
};
struct LoginUserIdList {
    int32_t user_id[kMaxLoginUsers];
};
struct Event {
    int32_t type;
    int32_t user_id;
};

PS4_API int32_t sceUserServiceInitialize(const InitializeParams* params);
PS4_API int32_t sceUserServiceTerminate();
PS4_API int32_t sceUserServiceGetInitialUser(int32_t* user_id);
/// [kUserId, -1, -1, -1].
PS4_API int32_t sceUserServiceGetLoginUserIdList(LoginUserIdList* list);
/// Always kErrorNoEvent once initialized: the user logged in before the title started.
PS4_API int32_t sceUserServiceGetEvent(Event* event);
/// kUserName, NUL-terminated, for kUserId. Another id: kErrorNotLoggedIn (kUserIdInvalid:
/// kErrorInvalidArgument); a null buffer: kErrorInvalidArgument; a buffer smaller than the
/// name and its NUL: kErrorBufferTooShort.
PS4_API int32_t sceUserServiceGetUserName(int32_t user_id, char* name, size_t size);

}  // namespace ps4::libSceUserService

PS4_DECLARE_NID_TABLE(libSceUserService);
