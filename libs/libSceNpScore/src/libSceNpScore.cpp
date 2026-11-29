// libSceNpScore: hand-written functions. Generated stubs live in libSceNpScore_stubs.gen.cpp.

#include "ps4/libSceNpScore.h"

#include "ps4/libSceUserService.h"

namespace {

// No title context or request id is ever handed out (none can be created without a PSN account).
int32_t no_such_id(int32_t /*id*/) { return ps4::libSceNpScore::kErrorInvalidId; }

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpScore {

int32_t sceNpScoreCreateNpTitleCtxA(uint32_t /*service_label*/, int32_t user_id) {
    if (user_id != libSceUserService::kUserId) return kErrorUserNotFound;
    return kErrorNotSignedUp;  // no PSN account: no rankings on PSN for this user
}

int32_t sceNpScoreCreateNpTitleCtx(uint32_t /*service_label*/, const void* self_np_id) {
    if (self_np_id == nullptr) return kErrorInvalidArgument;
    return kErrorNotSignedUp;
}

int32_t sceNpScoreCreateTitleCtx() { return kErrorNotSignedUp; }

int32_t sceNpScoreAbortRequest(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreCensorComment(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreCensorCommentAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreCreateRequest(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreDeleteNpTitleCtx(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreDeleteRequest(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetBoardInfo(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetBoardInfoAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetFriendsRankingA(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetFriendsRankingForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetGameData(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetGameDataAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetGameDataByAccountId(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByAccountId(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByAccountIdForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByAccountIdPcId(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByAccountIdPcIdForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByNpId(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByNpIdAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByNpIdPcId(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByNpIdPcIdAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByRange(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByRangeA(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByRangeAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreGetRankingByRangeForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpScorePollAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreRecordGameData(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreRecordGameDataAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreRecordScore(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreRecordScoreAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreSanitizeComment(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreSanitizeCommentAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreSetPlayerCharacterId(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreSetTimeout(int32_t id) { return no_such_id(id); }
int32_t sceNpScoreWaitAsync(int32_t id) { return no_such_id(id); }

}  // namespace ps4::libSceNpScore

// ---- Guest entry points -------------------------------------------------------
namespace score = ps4::libSceNpScore;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpScoreCreateNpTitleCtxA(uint32_t service_label, int32_t user_id) {
    return ps4::guest_call<&score::sceNpScoreCreateNpTitleCtxA>("sceNpScoreCreateNpTitleCtxA", service_label, user_id);
}
PS4_REGISTER_NID("GWnWQNXZH5M", "sceNpScoreCreateNpTitleCtxA", sceNpScoreCreateNpTitleCtxA);

PS4_API int32_t PS4_SYSV_ABI sceNpScoreCreateNpTitleCtx(uint32_t service_label, const void* self_np_id) {
    return ps4::guest_call<&score::sceNpScoreCreateNpTitleCtx>("sceNpScoreCreateNpTitleCtx", service_label, self_np_id);
}
PS4_REGISTER_NID("KnNA1TEgtBI", "sceNpScoreCreateNpTitleCtx", sceNpScoreCreateNpTitleCtx);

PS4_API int32_t PS4_SYSV_ABI sceNpScoreCreateTitleCtx() {
    return ps4::guest_call<&score::sceNpScoreCreateTitleCtx>("sceNpScoreCreateTitleCtx");
}
PS4_REGISTER_NID("qW9M0bQ-Zx0", "sceNpScoreCreateTitleCtx", sceNpScoreCreateTitleCtx);

PS4_API int32_t PS4_SYSV_ABI sceNpScoreAbortRequest(int32_t id) { return ps4::guest_call<&score::sceNpScoreAbortRequest>("sceNpScoreAbortRequest", id); }
PS4_REGISTER_NID("1i7kmKbX6hk", "sceNpScoreAbortRequest", sceNpScoreAbortRequest);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreCensorComment(int32_t id) { return ps4::guest_call<&score::sceNpScoreCensorComment>("sceNpScoreCensorComment", id); }
PS4_REGISTER_NID("2b3TI0mDYiI", "sceNpScoreCensorComment", sceNpScoreCensorComment);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreCensorCommentAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreCensorCommentAsync>("sceNpScoreCensorCommentAsync", id); }
PS4_REGISTER_NID("4eOvDyN-aZc", "sceNpScoreCensorCommentAsync", sceNpScoreCensorCommentAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreCreateRequest(int32_t id) { return ps4::guest_call<&score::sceNpScoreCreateRequest>("sceNpScoreCreateRequest", id); }
PS4_REGISTER_NID("gW8qyjYrUbk", "sceNpScoreCreateRequest", sceNpScoreCreateRequest);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreDeleteNpTitleCtx(int32_t id) { return ps4::guest_call<&score::sceNpScoreDeleteNpTitleCtx>("sceNpScoreDeleteNpTitleCtx", id); }
PS4_REGISTER_NID("G0pE+RNCwfk", "sceNpScoreDeleteNpTitleCtx", sceNpScoreDeleteNpTitleCtx);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreDeleteRequest(int32_t id) { return ps4::guest_call<&score::sceNpScoreDeleteRequest>("sceNpScoreDeleteRequest", id); }
PS4_REGISTER_NID("dK8-SgYf6r4", "sceNpScoreDeleteRequest", sceNpScoreDeleteRequest);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetBoardInfo(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetBoardInfo>("sceNpScoreGetBoardInfo", id); }
PS4_REGISTER_NID("LoVMVrijVOk", "sceNpScoreGetBoardInfo", sceNpScoreGetBoardInfo);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetBoardInfoAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetBoardInfoAsync>("sceNpScoreGetBoardInfoAsync", id); }
PS4_REGISTER_NID("Q0Avi9kebsY", "sceNpScoreGetBoardInfoAsync", sceNpScoreGetBoardInfoAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetFriendsRankingA(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetFriendsRankingA>("sceNpScoreGetFriendsRankingA", id); }
PS4_REGISTER_NID("gMbOn+-6eXA", "sceNpScoreGetFriendsRankingA", sceNpScoreGetFriendsRankingA);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetFriendsRankingForCrossSave(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetFriendsRankingForCrossSave>("sceNpScoreGetFriendsRankingForCrossSave", id); }
PS4_REGISTER_NID("AgcxgceaH8k", "sceNpScoreGetFriendsRankingForCrossSave", sceNpScoreGetFriendsRankingForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetGameData(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetGameData>("sceNpScoreGetGameData", id); }
PS4_REGISTER_NID("zKoVok6FFEI", "sceNpScoreGetGameData", sceNpScoreGetGameData);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetGameDataAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetGameDataAsync>("sceNpScoreGetGameDataAsync", id); }
PS4_REGISTER_NID("JjOFRVPdQWc", "sceNpScoreGetGameDataAsync", sceNpScoreGetGameDataAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetGameDataByAccountId(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetGameDataByAccountId>("sceNpScoreGetGameDataByAccountId", id); }
PS4_REGISTER_NID("Lmtc9GljeUA", "sceNpScoreGetGameDataByAccountId", sceNpScoreGetGameDataByAccountId);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByAccountId(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByAccountId>("sceNpScoreGetRankingByAccountId", id); }
PS4_REGISTER_NID("K9tlODTQx3c", "sceNpScoreGetRankingByAccountId", sceNpScoreGetRankingByAccountId);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByAccountIdForCrossSave(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByAccountIdForCrossSave>("sceNpScoreGetRankingByAccountIdForCrossSave", id); }
PS4_REGISTER_NID("3Ybj4E1qNtY", "sceNpScoreGetRankingByAccountIdForCrossSave", sceNpScoreGetRankingByAccountIdForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByAccountIdPcId(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByAccountIdPcId>("sceNpScoreGetRankingByAccountIdPcId", id); }
PS4_REGISTER_NID("wJPWycVGzrs", "sceNpScoreGetRankingByAccountIdPcId", sceNpScoreGetRankingByAccountIdPcId);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByAccountIdPcIdForCrossSave(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByAccountIdPcIdForCrossSave>("sceNpScoreGetRankingByAccountIdPcIdForCrossSave", id); }
PS4_REGISTER_NID("oXjVieH6ZGQ", "sceNpScoreGetRankingByAccountIdPcIdForCrossSave", sceNpScoreGetRankingByAccountIdPcIdForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByNpId(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByNpId>("sceNpScoreGetRankingByNpId", id); }
PS4_REGISTER_NID("9mZEgoiEq6Y", "sceNpScoreGetRankingByNpId", sceNpScoreGetRankingByNpId);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByNpIdAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByNpIdAsync>("sceNpScoreGetRankingByNpIdAsync", id); }
PS4_REGISTER_NID("Rd27dqUFZV8", "sceNpScoreGetRankingByNpIdAsync", sceNpScoreGetRankingByNpIdAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByNpIdPcId(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByNpIdPcId>("sceNpScoreGetRankingByNpIdPcId", id); }
PS4_REGISTER_NID("ETS-uM-vH9Q", "sceNpScoreGetRankingByNpIdPcId", sceNpScoreGetRankingByNpIdPcId);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByNpIdPcIdAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByNpIdPcIdAsync>("sceNpScoreGetRankingByNpIdPcIdAsync", id); }
PS4_REGISTER_NID("FsouSN0ykN8", "sceNpScoreGetRankingByNpIdPcIdAsync", sceNpScoreGetRankingByNpIdPcIdAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByRange(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByRange>("sceNpScoreGetRankingByRange", id); }
PS4_REGISTER_NID("KBHxDjyk-jA", "sceNpScoreGetRankingByRange", sceNpScoreGetRankingByRange);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByRangeA(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByRangeA>("sceNpScoreGetRankingByRangeA", id); }
PS4_REGISTER_NID("MA9vSt7JImY", "sceNpScoreGetRankingByRangeA", sceNpScoreGetRankingByRangeA);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByRangeAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByRangeAsync>("sceNpScoreGetRankingByRangeAsync", id); }
PS4_REGISTER_NID("rShmqXHwoQE", "sceNpScoreGetRankingByRangeAsync", sceNpScoreGetRankingByRangeAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreGetRankingByRangeForCrossSave(int32_t id) { return ps4::guest_call<&score::sceNpScoreGetRankingByRangeForCrossSave>("sceNpScoreGetRankingByRangeForCrossSave", id); }
PS4_REGISTER_NID("nRoYV2yeUuw", "sceNpScoreGetRankingByRangeForCrossSave", sceNpScoreGetRankingByRangeForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpScorePollAsync(int32_t id) { return ps4::guest_call<&score::sceNpScorePollAsync>("sceNpScorePollAsync", id); }
PS4_REGISTER_NID("m1DfNRstkSQ", "sceNpScorePollAsync", sceNpScorePollAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreRecordGameData(int32_t id) { return ps4::guest_call<&score::sceNpScoreRecordGameData>("sceNpScoreRecordGameData", id); }
PS4_REGISTER_NID("bcoVwcBjQ9E", "sceNpScoreRecordGameData", sceNpScoreRecordGameData);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreRecordGameDataAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreRecordGameDataAsync>("sceNpScoreRecordGameDataAsync", id); }
PS4_REGISTER_NID("1gL5PwYzrrw", "sceNpScoreRecordGameDataAsync", sceNpScoreRecordGameDataAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreRecordScore(int32_t id) { return ps4::guest_call<&score::sceNpScoreRecordScore>("sceNpScoreRecordScore", id); }
PS4_REGISTER_NID("zT0XBtgtOSI", "sceNpScoreRecordScore", sceNpScoreRecordScore);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreRecordScoreAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreRecordScoreAsync>("sceNpScoreRecordScoreAsync", id); }
PS4_REGISTER_NID("ANJssPz3mY0", "sceNpScoreRecordScoreAsync", sceNpScoreRecordScoreAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreSanitizeComment(int32_t id) { return ps4::guest_call<&score::sceNpScoreSanitizeComment>("sceNpScoreSanitizeComment", id); }
PS4_REGISTER_NID("r4oAo9in0TA", "sceNpScoreSanitizeComment", sceNpScoreSanitizeComment);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreSanitizeCommentAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreSanitizeCommentAsync>("sceNpScoreSanitizeCommentAsync", id); }
PS4_REGISTER_NID("3UVqGJeDf30", "sceNpScoreSanitizeCommentAsync", sceNpScoreSanitizeCommentAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreSetPlayerCharacterId(int32_t id) { return ps4::guest_call<&score::sceNpScoreSetPlayerCharacterId>("sceNpScoreSetPlayerCharacterId", id); }
PS4_REGISTER_NID("bygbKdHmjn4", "sceNpScoreSetPlayerCharacterId", sceNpScoreSetPlayerCharacterId);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreSetTimeout(int32_t id) { return ps4::guest_call<&score::sceNpScoreSetTimeout>("sceNpScoreSetTimeout", id); }
PS4_REGISTER_NID("S3xZj35v8Z8", "sceNpScoreSetTimeout", sceNpScoreSetTimeout);
PS4_API int32_t PS4_SYSV_ABI sceNpScoreWaitAsync(int32_t id) { return ps4::guest_call<&score::sceNpScoreWaitAsync>("sceNpScoreWaitAsync", id); }
PS4_REGISTER_NID("fqk8SC63p1U", "sceNpScoreWaitAsync", sceNpScoreWaitAsync);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpScore)
