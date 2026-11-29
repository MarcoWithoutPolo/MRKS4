#pragma once
// libSceNpTus — clean-room native replacement for NP title user storage (TUS: per-user
// variables and data kept on PSN servers) and title small storage (TSS).
//
// The local user has no PSN account (owner decision, docs/np_offline.md), so creating a
// title context for that user fails with SCE_NP_ERROR_NOT_SIGNED_UP: the result God of War
// checks for to skip its online storage. Since no title context can exist, no request can
// either: every function that takes a title-context or request id answers
// SCE_NP_COMMUNITY_ERROR_INVALID_ID. No request ever reaches a server.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpTus {

inline constexpr int32_t kErrorUserNotFound = static_cast<int32_t>(0x80550007u);  // SCE_NP_ERROR_USER_NOT_FOUND
inline constexpr int32_t kErrorNotSignedUp = static_cast<int32_t>(0x8055000Au);   // SCE_NP_ERROR_NOT_SIGNED_UP
inline constexpr int32_t kErrorInvalidArgument = static_cast<int32_t>(0x80550704u);  // SCE_NP_COMMUNITY_ERROR_INVALID_ARGUMENT
inline constexpr int32_t kErrorInvalidId = static_cast<int32_t>(0x8055070Eu);        // SCE_NP_COMMUNITY_ERROR_INVALID_ID

/// Priority and CPU affinity of the library's worker thread. Recorded (thread_param()); no
/// worker runs, since nothing is sent anywhere.
PS4_API int32_t sceNpTusSetThreadParam(int32_t priority, uint64_t cpu_affinity_mask);
struct ThreadParam {
    int32_t priority;
    uint64_t cpu_affinity_mask;
};
PS4_API ThreadParam thread_param();

/// Title context for `user_id`'s storage under a service label: kErrorNotSignedUp for the
/// logged-in user (no PSN account), kErrorUserNotFound for any other id.
PS4_API int32_t sceNpTssCreateNpTitleCtxA(uint32_t service_label, int32_t user_id);
/// The same for title user storage (God of War: edi = service label, esi = user id).
PS4_API int32_t sceNpTusCreateNpTitleCtxA(uint32_t service_label, int32_t user_id);
/// Older forms for the signed-in user, named by its SceNpId: nobody is signed in, so
/// kErrorNotSignedUp (kErrorInvalidArgument for a NULL id).
PS4_API int32_t sceNpTssCreateNpTitleCtx(uint32_t service_label, const void* self_np_id);
PS4_API int32_t sceNpTusCreateNpTitleCtx(uint32_t service_label, const void* self_np_id);
/// Oldest form (communication id and passphrase of the title, plus the signed-in user's
/// SceNpId): kErrorNotSignedUp.
PS4_API int32_t sceNpTusCreateTitleCtx();

/// Everything else takes a title-context id or a request id first (God of War passes it in
/// edi) and answers kErrorInvalidId: no title context, so no request, can exist.
PS4_API int32_t sceNpTssGetData(int32_t id);
PS4_API int32_t sceNpTssGetDataAsync(int32_t id);
PS4_API int32_t sceNpTssGetSmallStorage(int32_t id);
PS4_API int32_t sceNpTssGetSmallStorageAsync(int32_t id);
PS4_API int32_t sceNpTssGetStorage(int32_t id);
PS4_API int32_t sceNpTssGetStorageAsync(int32_t id);
PS4_API int32_t sceNpTusAbortRequest(int32_t id);
PS4_API int32_t sceNpTusAddAndGetVariable(int32_t id);
PS4_API int32_t sceNpTusAddAndGetVariableA(int32_t id);
PS4_API int32_t sceNpTusAddAndGetVariableAsync(int32_t id);
PS4_API int32_t sceNpTusAddAndGetVariableAVUser(int32_t id);
PS4_API int32_t sceNpTusAddAndGetVariableForCrossSave(int32_t id);
PS4_API int32_t sceNpTusAddAndGetVariableForCrossSaveVUser(int32_t id);
PS4_API int32_t sceNpTusAddAndGetVariableVUser(int32_t id);
PS4_API int32_t sceNpTusAddAndGetVariableVUserAsync(int32_t id);
PS4_API int32_t sceNpTusCreateRequest(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotData(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotDataA(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotDataAsync(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotDataVUser(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotDataVUserAsync(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotVariable(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotVariableAsync(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotVariableVUser(int32_t id);
PS4_API int32_t sceNpTusDeleteMultiSlotVariableVUserAsync(int32_t id);
PS4_API int32_t sceNpTusDeleteNpTitleCtx(int32_t id);
PS4_API int32_t sceNpTusDeleteRequest(int32_t id);
PS4_API int32_t sceNpTusGetData(int32_t id);
PS4_API int32_t sceNpTusGetDataA(int32_t id);
PS4_API int32_t sceNpTusGetDataAsync(int32_t id);
PS4_API int32_t sceNpTusGetDataAVUser(int32_t id);
PS4_API int32_t sceNpTusGetDataForCrossSave(int32_t id);
PS4_API int32_t sceNpTusGetDataForCrossSaveVUser(int32_t id);
PS4_API int32_t sceNpTusGetDataVUser(int32_t id);
PS4_API int32_t sceNpTusGetDataVUserAsync(int32_t id);
PS4_API int32_t sceNpTusGetFriendsDataStatusA(int32_t id);
PS4_API int32_t sceNpTusGetFriendsDataStatusForCrossSave(int32_t id);
PS4_API int32_t sceNpTusGetFriendsVariableA(int32_t id);
PS4_API int32_t sceNpTusGetFriendsVariableForCrossSave(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotDataStatus(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotDataStatusAsync(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotDataStatusVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotDataStatusVUserAsync(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotVariable(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotVariableA(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotVariableAsync(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotVariableAVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotVariableForCrossSave(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotVariableForCrossSaveVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotVariableVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiSlotVariableVUserAsync(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserDataStatus(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserDataStatusA(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserDataStatusAsync(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserDataStatusAVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserDataStatusForCrossSave(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserDataStatusForCrossSaveVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserDataStatusVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserDataStatusVUserAsync(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserVariable(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserVariableA(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserVariableAsync(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserVariableAVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserVariableForCrossSave(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserVariableForCrossSaveVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserVariableVUser(int32_t id);
PS4_API int32_t sceNpTusGetMultiUserVariableVUserAsync(int32_t id);
PS4_API int32_t sceNpTusPollAsync(int32_t id);
PS4_API int32_t sceNpTusSetData(int32_t id);
PS4_API int32_t sceNpTusSetDataA(int32_t id);
PS4_API int32_t sceNpTusSetDataAsync(int32_t id);
PS4_API int32_t sceNpTusSetDataAVUser(int32_t id);
PS4_API int32_t sceNpTusSetDataVUser(int32_t id);
PS4_API int32_t sceNpTusSetDataVUserAsync(int32_t id);
PS4_API int32_t sceNpTusSetMultiSlotVariable(int32_t id);
PS4_API int32_t sceNpTusSetMultiSlotVariableA(int32_t id);
PS4_API int32_t sceNpTusSetMultiSlotVariableAsync(int32_t id);
PS4_API int32_t sceNpTusSetMultiSlotVariableVUser(int32_t id);
PS4_API int32_t sceNpTusSetMultiSlotVariableVUserAsync(int32_t id);
PS4_API int32_t sceNpTusSetTimeout(int32_t id);
PS4_API int32_t sceNpTusTryAndSetVariable(int32_t id);
PS4_API int32_t sceNpTusTryAndSetVariableA(int32_t id);
PS4_API int32_t sceNpTusTryAndSetVariableAsync(int32_t id);
PS4_API int32_t sceNpTusTryAndSetVariableAVUser(int32_t id);
PS4_API int32_t sceNpTusTryAndSetVariableForCrossSave(int32_t id);
PS4_API int32_t sceNpTusTryAndSetVariableForCrossSaveVUser(int32_t id);
PS4_API int32_t sceNpTusTryAndSetVariableVUser(int32_t id);
PS4_API int32_t sceNpTusTryAndSetVariableVUserAsync(int32_t id);
PS4_API int32_t sceNpTusWaitAsync(int32_t id);

}  // namespace ps4::libSceNpTus

PS4_DECLARE_NID_TABLE(libSceNpTus);
