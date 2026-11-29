#pragma once
// libSceNpScore — clean-room native replacement for NP score ranking (per-title leaderboards
// kept on PSN servers).
//
// The local user has no PSN account (owner decision, docs/np_offline.md). Creating a title
// context for that user fails with SCE_NP_ERROR_NOT_SIGNED_UP, as libSceNpTus's
// sceNpTssCreateNpTitleCtxA does (God of War checks that code after the TUS call). Since no title
// context can exist, no request can either: every function that takes a title-context or
// request id answers SCE_NP_COMMUNITY_ERROR_INVALID_ID. Nothing is ever sent to a server.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpScore {

inline constexpr int32_t kErrorUserNotFound = static_cast<int32_t>(0x80550007u);       // SCE_NP_ERROR_USER_NOT_FOUND
inline constexpr int32_t kErrorNotSignedUp = static_cast<int32_t>(0x8055000Au);        // SCE_NP_ERROR_NOT_SIGNED_UP
inline constexpr int32_t kErrorInvalidArgument = static_cast<int32_t>(0x80550704u);    // SCE_NP_COMMUNITY_ERROR_INVALID_ARGUMENT
inline constexpr int32_t kErrorInvalidId = static_cast<int32_t>(0x8055070Eu);          // SCE_NP_COMMUNITY_ERROR_INVALID_ID

/// Title context for `user_id`'s rankings under a service label (God of War: edi = service
/// label, esi = user id): kErrorNotSignedUp for the logged-in user, kErrorUserNotFound for any
/// other id.
PS4_API int32_t sceNpScoreCreateNpTitleCtxA(uint32_t service_label, int32_t user_id);
/// Older form for the signed-in user, named by its SceNpId: nobody is signed in, so
/// kErrorNotSignedUp (kErrorInvalidArgument for a NULL id).
PS4_API int32_t sceNpScoreCreateNpTitleCtx(uint32_t service_label, const void* self_np_id);
/// Oldest form (communication id and passphrase of the title, plus the signed-in user's
/// SceNpId): kErrorNotSignedUp.
PS4_API int32_t sceNpScoreCreateTitleCtx();

/// Everything else takes a title-context id or a request id first (God of War passes it in
/// edi) and answers kErrorInvalidId: no title context, so no request, can exist.
PS4_API int32_t sceNpScoreAbortRequest(int32_t id);
PS4_API int32_t sceNpScoreCensorComment(int32_t id);
PS4_API int32_t sceNpScoreCensorCommentAsync(int32_t id);
PS4_API int32_t sceNpScoreCreateRequest(int32_t id);
PS4_API int32_t sceNpScoreDeleteNpTitleCtx(int32_t id);
PS4_API int32_t sceNpScoreDeleteRequest(int32_t id);
PS4_API int32_t sceNpScoreGetBoardInfo(int32_t id);
PS4_API int32_t sceNpScoreGetBoardInfoAsync(int32_t id);
PS4_API int32_t sceNpScoreGetFriendsRankingA(int32_t id);
PS4_API int32_t sceNpScoreGetFriendsRankingForCrossSave(int32_t id);
PS4_API int32_t sceNpScoreGetGameData(int32_t id);
PS4_API int32_t sceNpScoreGetGameDataAsync(int32_t id);
PS4_API int32_t sceNpScoreGetGameDataByAccountId(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByAccountId(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByAccountIdForCrossSave(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByAccountIdPcId(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByAccountIdPcIdForCrossSave(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByNpId(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByNpIdAsync(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByNpIdPcId(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByNpIdPcIdAsync(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByRange(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByRangeA(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByRangeAsync(int32_t id);
PS4_API int32_t sceNpScoreGetRankingByRangeForCrossSave(int32_t id);
PS4_API int32_t sceNpScorePollAsync(int32_t id);
PS4_API int32_t sceNpScoreRecordGameData(int32_t id);
PS4_API int32_t sceNpScoreRecordGameDataAsync(int32_t id);
PS4_API int32_t sceNpScoreRecordScore(int32_t id);
PS4_API int32_t sceNpScoreRecordScoreAsync(int32_t id);
PS4_API int32_t sceNpScoreSanitizeComment(int32_t id);
PS4_API int32_t sceNpScoreSanitizeCommentAsync(int32_t id);
PS4_API int32_t sceNpScoreSetPlayerCharacterId(int32_t id);
PS4_API int32_t sceNpScoreSetTimeout(int32_t id);
PS4_API int32_t sceNpScoreWaitAsync(int32_t id);

}  // namespace ps4::libSceNpScore

PS4_DECLARE_NID_TABLE(libSceNpScore);
