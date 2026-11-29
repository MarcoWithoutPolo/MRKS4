// Tests for libSceNpScore (AGENTS.md §4): native API ps4::libSceNpScore::* and its NID table.

#include <cstring>

#include "ps4/libSceNpScore.h"
#include "test_framework.hpp"

namespace score = ps4::libSceNpScore;

namespace {
const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpScore_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}
}  // namespace

TEST_CASE(sceNpScoreCreateNpTitleCtxA_the_user_has_no_psn_account) {
    CHECK_EQ(score::sceNpScoreCreateNpTitleCtxA(0, 1), score::kErrorNotSignedUp);
    CHECK_EQ(score::kErrorNotSignedUp, static_cast<int32_t>(0x8055000Au));
    CHECK_EQ(score::sceNpScoreCreateNpTitleCtxA(0, 7), score::kErrorUserNotFound);
    CHECK_EQ(score::kErrorUserNotFound, static_cast<int32_t>(0x80550007u));
    const uint8_t np_id[36] = {};
    CHECK_EQ(score::sceNpScoreCreateNpTitleCtx(0, np_id), score::kErrorNotSignedUp);
    CHECK_EQ(score::sceNpScoreCreateNpTitleCtx(0, nullptr), score::kErrorInvalidArgument);
    CHECK_EQ(score::kErrorInvalidArgument, static_cast<int32_t>(0x80550704u));
    CHECK_EQ(score::sceNpScoreCreateTitleCtx(), score::kErrorNotSignedUp);
    for (const char* name : {"sceNpScoreCreateNpTitleCtxA", "sceNpScoreCreateNpTitleCtx", "sceNpScoreCreateTitleCtx"}) {
        const ps4::NidEntry* e = find_entry(name);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(score_ids_never_exist) {
    struct Fn {
        const char* name;
        int32_t (*fn)(int32_t);
    };
    const Fn fns[] = {
        {"sceNpScoreAbortRequest", &score::sceNpScoreAbortRequest},
        {"sceNpScoreCensorComment", &score::sceNpScoreCensorComment},
        {"sceNpScoreCensorCommentAsync", &score::sceNpScoreCensorCommentAsync},
        {"sceNpScoreCreateRequest", &score::sceNpScoreCreateRequest},
        {"sceNpScoreDeleteNpTitleCtx", &score::sceNpScoreDeleteNpTitleCtx},
        {"sceNpScoreDeleteRequest", &score::sceNpScoreDeleteRequest},
        {"sceNpScoreGetBoardInfo", &score::sceNpScoreGetBoardInfo},
        {"sceNpScoreGetBoardInfoAsync", &score::sceNpScoreGetBoardInfoAsync},
        {"sceNpScoreGetFriendsRankingA", &score::sceNpScoreGetFriendsRankingA},
        {"sceNpScoreGetFriendsRankingForCrossSave", &score::sceNpScoreGetFriendsRankingForCrossSave},
        {"sceNpScoreGetGameData", &score::sceNpScoreGetGameData},
        {"sceNpScoreGetGameDataAsync", &score::sceNpScoreGetGameDataAsync},
        {"sceNpScoreGetGameDataByAccountId", &score::sceNpScoreGetGameDataByAccountId},
        {"sceNpScoreGetRankingByAccountId", &score::sceNpScoreGetRankingByAccountId},
        {"sceNpScoreGetRankingByAccountIdForCrossSave", &score::sceNpScoreGetRankingByAccountIdForCrossSave},
        {"sceNpScoreGetRankingByAccountIdPcId", &score::sceNpScoreGetRankingByAccountIdPcId},
        {"sceNpScoreGetRankingByAccountIdPcIdForCrossSave", &score::sceNpScoreGetRankingByAccountIdPcIdForCrossSave},
        {"sceNpScoreGetRankingByNpId", &score::sceNpScoreGetRankingByNpId},
        {"sceNpScoreGetRankingByNpIdAsync", &score::sceNpScoreGetRankingByNpIdAsync},
        {"sceNpScoreGetRankingByNpIdPcId", &score::sceNpScoreGetRankingByNpIdPcId},
        {"sceNpScoreGetRankingByNpIdPcIdAsync", &score::sceNpScoreGetRankingByNpIdPcIdAsync},
        {"sceNpScoreGetRankingByRange", &score::sceNpScoreGetRankingByRange},
        {"sceNpScoreGetRankingByRangeA", &score::sceNpScoreGetRankingByRangeA},
        {"sceNpScoreGetRankingByRangeAsync", &score::sceNpScoreGetRankingByRangeAsync},
        {"sceNpScoreGetRankingByRangeForCrossSave", &score::sceNpScoreGetRankingByRangeForCrossSave},
        {"sceNpScorePollAsync", &score::sceNpScorePollAsync},
        {"sceNpScoreRecordGameData", &score::sceNpScoreRecordGameData},
        {"sceNpScoreRecordGameDataAsync", &score::sceNpScoreRecordGameDataAsync},
        {"sceNpScoreRecordScore", &score::sceNpScoreRecordScore},
        {"sceNpScoreRecordScoreAsync", &score::sceNpScoreRecordScoreAsync},
        {"sceNpScoreSanitizeComment", &score::sceNpScoreSanitizeComment},
        {"sceNpScoreSanitizeCommentAsync", &score::sceNpScoreSanitizeCommentAsync},
        {"sceNpScoreSetPlayerCharacterId", &score::sceNpScoreSetPlayerCharacterId},
        {"sceNpScoreSetTimeout", &score::sceNpScoreSetTimeout},
        {"sceNpScoreWaitAsync", &score::sceNpScoreWaitAsync},
    };
    CHECK_EQ(score::kErrorInvalidId, static_cast<int32_t>(0x8055070Eu));
    for (const Fn& f : fns) {
        for (int32_t id : {0, 1, 7, -1}) CHECK_EQ(f.fn(id), score::kErrorInvalidId);
        const ps4::NidEntry* e = find_entry(f.name);
        CHECK(e != nullptr && e->implemented);
    }
}

TEST_CASE(score_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpScore_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{38});  // dynlib.xml (28) + docs/nids_extra.csv lines for libSceNpScore (10)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
