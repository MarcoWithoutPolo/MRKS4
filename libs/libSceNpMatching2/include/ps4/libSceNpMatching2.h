#pragma once
// libSceNpMatching2 — clean-room native replacement for NP matching 2 (PSN matchmaking: worlds,
// rooms and peer signaling).
//
// The library starts and stops (Initialize / Terminate, pool sizes recorded). Everything else
// runs on a matching context for a signed-in user, and the local user has no PSN account (owner
// decision, docs/np_offline.md): creating a context fails with
// SCE_NP_MATCHING2_ERROR_NOT_NP_SIGN_IN for the logged-in user (SCE_NP_ERROR_USER_NOT_FOUND for
// any other id), so every function that takes a context id answers
// SCE_NP_MATCHING2_ERROR_CONTEXT_NOT_FOUND. Before Initialize (or after Terminate) they all answer
// SCE_NP_MATCHING2_ERROR_NOT_INITIALIZED, which God of War's NpToolkit2 tolerates from the
// memory queries. Nothing is ever sent to a server.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpMatching2 {

inline constexpr int32_t kErrorUserNotFound = static_cast<int32_t>(0x80550007u);        // SCE_NP_ERROR_USER_NOT_FOUND
inline constexpr int32_t kErrorAlreadyInitialized = static_cast<int32_t>(0x80550C02u);  // SCE_NP_MATCHING2_ERROR_ALREADY_INITIALIZED
inline constexpr int32_t kErrorNotInitialized = static_cast<int32_t>(0x80550C03u);      // SCE_NP_MATCHING2_ERROR_NOT_INITIALIZED
inline constexpr int32_t kErrorContextNotFound = static_cast<int32_t>(0x80550C06u);     // SCE_NP_MATCHING2_ERROR_CONTEXT_NOT_FOUND
inline constexpr int32_t kErrorInvalidArgument = static_cast<int32_t>(0x80550C0Au);     // SCE_NP_MATCHING2_ERROR_INVALID_ARGUMENT
inline constexpr int32_t kErrorNotNpSignIn = static_cast<int32_t>(0x80550C2Fu);         // SCE_NP_MATCHING2_ERROR_NOT_NP_SIGN_IN

/// SceNpMatching2InitializeParameter as God of War's NpToolkit2 fills it: the pool size first, the
/// structure size (0x30) at 0x20 and the SSL pool size at 0x28. The three fields in between
/// (thread settings) are zero there; they are recorded as given.
struct InitializeParameter {
    uint64_t pool_size;
    uint64_t thread_settings[3];
    uint64_t size;
    uint64_t ssl_pool_size;
};
static_assert(sizeof(InitializeParameter) == 0x30);
/// Starts the library: records the parameter (ssl_pool_size only when size covers it).
/// kErrorInvalidArgument for NULL, kErrorAlreadyInitialized for a second call.
PS4_API int32_t sceNpMatching2Initialize(const InitializeParameter* param);
/// kErrorNotInitialized unless started.
PS4_API int32_t sceNpMatching2Terminate();
PS4_API bool initialized();
/// The parameter recorded by the last successful Initialize.
PS4_API InitializeParameter initialize_parameter();

/// Memory statistics of the pools: kErrorNotInitialized before Initialize (God of War tolerates
/// that). Once started they fail loudly: the statistics layout is not documented.
PS4_API int32_t sceNpMatching2GetMemoryInfo(void* info);
PS4_API int32_t sceNpMatching2GetSslMemoryInfo(void* info);

/// SceNpMatching2CreateContextParamA as God of War's NpToolkit2 fills it.
struct CreateContextParamA {
    int32_t user_id;
    uint32_t service_label;
    uint64_t size;  // 0x10
};
static_assert(sizeof(CreateContextParamA) == 0x10);
/// A matching context for a user: kErrorNotInitialized, kErrorInvalidArgument (NULL parameter or
/// output, wrong size), then kErrorNotNpSignIn for the logged-in user (no PSN account) and
/// kErrorUserNotFound otherwise. The output is never written.
PS4_API int32_t sceNpMatching2CreateContextA(const CreateContextParamA* param, uint16_t* context_id);
/// Older form for the signed-in user, named by its SceNpId: kErrorNotInitialized, else
/// kErrorNotNpSignIn.
PS4_API int32_t sceNpMatching2CreateContext();

/// Every other function takes a context id first (God of War passes it zero-extended in edi):
/// kErrorNotInitialized, else kErrorContextNotFound, since no context can exist.
PS4_API int32_t sceNpMatching2AbortContextStart(uint16_t context_id);
PS4_API int32_t sceNpMatching2ContextStart(uint16_t context_id);
PS4_API int32_t sceNpMatching2ContextStop(uint16_t context_id);
PS4_API int32_t sceNpMatching2CreateJoinRoom(uint16_t context_id);
PS4_API int32_t sceNpMatching2CreateJoinRoomA(uint16_t context_id);
PS4_API int32_t sceNpMatching2DestroyContext(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetLobbyInfoList(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetRoomDataExternalList(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetRoomDataInternal(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetRoomMemberDataExternalList(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetRoomMemberDataInternal(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetRoomMemberIdListLocal(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetRoomPasswordLocal(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetServerId(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetSignalingOptParamLocal(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetUserInfoList(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetUserInfoListA(uint16_t context_id);
PS4_API int32_t sceNpMatching2GetWorldInfoList(uint16_t context_id);
PS4_API int32_t sceNpMatching2GrantRoomOwner(uint16_t context_id);
PS4_API int32_t sceNpMatching2JoinLobby(uint16_t context_id);
PS4_API int32_t sceNpMatching2JoinRoom(uint16_t context_id);
PS4_API int32_t sceNpMatching2JoinRoomA(uint16_t context_id);
PS4_API int32_t sceNpMatching2KickoutRoomMember(uint16_t context_id);
PS4_API int32_t sceNpMatching2LeaveLobby(uint16_t context_id);
PS4_API int32_t sceNpMatching2LeaveRoom(uint16_t context_id);
PS4_API int32_t sceNpMatching2RegisterContextCallback(uint16_t context_id);
PS4_API int32_t sceNpMatching2RegisterLobbyEventCallback(uint16_t context_id);
PS4_API int32_t sceNpMatching2RegisterLobbyMessageCallback(uint16_t context_id);
PS4_API int32_t sceNpMatching2RegisterRoomEventCallback(uint16_t context_id);
PS4_API int32_t sceNpMatching2RegisterRoomMessageCallback(uint16_t context_id);
PS4_API int32_t sceNpMatching2RegisterSignalingCallback(uint16_t context_id);
PS4_API int32_t sceNpMatching2SearchRoom(uint16_t context_id);
PS4_API int32_t sceNpMatching2SendLobbyChatMessage(uint16_t context_id);
PS4_API int32_t sceNpMatching2SendRoomChatMessage(uint16_t context_id);
PS4_API int32_t sceNpMatching2SendRoomMessage(uint16_t context_id);
PS4_API int32_t sceNpMatching2SetDefaultRequestOptParam(uint16_t context_id);
PS4_API int32_t sceNpMatching2SetRoomDataExternal(uint16_t context_id);
PS4_API int32_t sceNpMatching2SetRoomDataInternal(uint16_t context_id);
PS4_API int32_t sceNpMatching2SetRoomMemberDataInternal(uint16_t context_id);
PS4_API int32_t sceNpMatching2SetSignalingOptParam(uint16_t context_id);
PS4_API int32_t sceNpMatching2SetUserInfo(uint16_t context_id);
PS4_API int32_t sceNpMatching2SignalingCancelPeerNetInfo(uint16_t context_id);
PS4_API int32_t sceNpMatching2SignalingGetConnectionInfo(uint16_t context_id);
PS4_API int32_t sceNpMatching2SignalingGetConnectionInfoA(uint16_t context_id);
PS4_API int32_t sceNpMatching2SignalingGetConnectionStatus(uint16_t context_id);
PS4_API int32_t sceNpMatching2SignalingGetPeerNetInfo(uint16_t context_id);
PS4_API int32_t sceNpMatching2SignalingGetPeerNetInfoResult(uint16_t context_id);
PS4_API int32_t sceNpMatching2SignalingGetPingInfo(uint16_t context_id);

}  // namespace ps4::libSceNpMatching2

PS4_DECLARE_NID_TABLE(libSceNpMatching2);
