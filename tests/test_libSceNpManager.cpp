// Tests for libSceNpManager (AGENTS.md §4): native API ps4::libSceNpManager::*.

#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceNpManager.h"
#include "test_framework.hpp"

namespace np = ps4::libSceNpManager;

TEST_CASE(sceNpSetNpTitleId_records_the_title_identity) {
    CHECK_EQ(np::np_title_id(), std::string());
    np::NpTitleId id{};
    std::memcpy(id.id, "CUSA00001_00", 12);
    np::NpTitleSecret secret{};
    CHECK_EQ(np::sceNpSetNpTitleId(&id, &secret), PS4_OK);
    CHECK_EQ(np::np_title_id(), std::string("CUSA00001_00"));
    CHECK_THROWS_WITH(np::sceNpSetNpTitleId(nullptr, &secret), "null title id");
    np::NpTitleId bad{};
    std::memset(bad.id, 'A', sizeof bad.id);
    CHECK_THROWS_WITH(np::sceNpSetNpTitleId(&bad, &secret), "not NUL-terminated");

    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpManager_nid_table(&count);
    bool found = false;
    for (std::size_t i = 0; i < count; ++i) {
        found = found || (std::strcmp(table[i].name, "sceNpSetNpTitleId") == 0 && table[i].implemented);
    }
    CHECK(found);
}

TEST_CASE(sceNpGetOnlineId_the_user_has_no_psn_account) {
    np::NpOnlineId id;
    std::memset(&id, 0x5A, sizeof id);
    CHECK_EQ(np::sceNpGetOnlineId(1, &id), np::kErrorNotSignedUp);  // sceNpGetOnlineId
    CHECK_EQ(np::kErrorNotSignedUp, static_cast<int32_t>(0x8055000Au));
    CHECK_EQ(np::sceNpGetOnlineId(5, &id), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetOnlineId(1, nullptr), np::kErrorInvalidArgument);
    CHECK_EQ(static_cast<unsigned char>(id.data[0]), 0x5Au);  // never written
}

TEST_CASE(sceNpSetContentRestriction_and_sceNpGetState_offline) {
    const unsigned char countries[49 * 8] = {};
    np::ContentRestriction r{};
    r.size = sizeof r;
    r.default_age = 18;
    r.country_count = 49;  // the test title's call
    r.countries = countries;
    CHECK_EQ(np::sceNpSetContentRestriction(&r), PS4_OK);  // sceNpSetContentRestriction
    CHECK_EQ(np::content_default_age(), 18);
    np::ContentRestriction bad = r;
    bad.size = 16;
    CHECK_THROWS_WITH(np::sceNpSetContentRestriction(&bad), "structure size 16");
    bad = r;
    bad.countries = nullptr;
    CHECK_THROWS_WITH(np::sceNpSetContentRestriction(&bad), "without a list");

    int32_t st = -1;
    CHECK_EQ(np::sceNpGetState(1, &st), PS4_OK);  // sceNpGetState
    CHECK_EQ(st, np::kStateSignedOut);
    CHECK_THROWS_WITH(np::sceNpGetState(5, &st), "not logged in");

    int dummy = 0;
    const int32_t a = np::sceNpRegisterStateCallbackA(&dummy, nullptr);  // sceNpRegisterStateCallbackA
    const int32_t b = np::sceNpRegisterGamePresenceCallbackA(&dummy, &dummy);  // sceNpRegisterGamePresenceCallbackA
    CHECK(a > 0);
    CHECK(b > a);
    CHECK_EQ(np::registered_callbacks(), std::size_t{2});
    CHECK_THROWS_WITH(np::sceNpRegisterStateCallbackA(nullptr, nullptr), "null callback");
    CHECK_EQ(np::sceNpCheckCallback(), PS4_OK);  // sceNpCheckCallback: nothing to deliver offline
}

namespace {
bool implemented(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpManager_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return table[i].implemented;
    }
    return false;
}
void dummy_callback() {}
}  // namespace

TEST_CASE(np_callbacks_register_and_unregister) {
    auto* cb = reinterpret_cast<np::NpCallback>(&dummy_callback);
    const std::size_t before = np::registered_callbacks();
    const int32_t a = np::sceNpRegisterStateCallback(cb, nullptr);
    const int32_t b = np::sceNpRegisterGamePresenceCallback(cb, nullptr);
    const int32_t c = np::sceNpRegisterStateCallbackForToolkit(cb, nullptr);  // as God of War's NpToolkit2
    CHECK(a > 0 && b > 0 && c > 0);
    CHECK_EQ(np::registered_callbacks(), before + 3);
    CHECK_EQ(np::sceNpUnregisterStateCallback(a), PS4_OK);
    CHECK_EQ(np::sceNpUnregisterStateCallback(b), PS4_OK);
    CHECK_EQ(np::sceNpUnregisterStateCallbackForToolkit(c), PS4_OK);
    CHECK_EQ(np::registered_callbacks(), before);
    CHECK_EQ(np::sceNpUnregisterStateCallback(a), np::kErrorCallbackNotRegistered);
    CHECK_EQ(np::sceNpUnregisterStateCallbackForToolkit(c), np::kErrorCallbackNotRegistered);
    CHECK_EQ(np::kErrorCallbackNotRegistered, static_cast<int32_t>(0x80550009u));
    CHECK_EQ(np::sceNpCheckCallbackForLib(), PS4_OK);
    for (const char* n : {"sceNpRegisterStateCallback", "sceNpRegisterGamePresenceCallback",
                          "sceNpRegisterStateCallbackForToolkit", "sceNpUnregisterStateCallback",
                          "sceNpUnregisterStateCallbackForToolkit", "sceNpCheckCallbackForLib"}) {
        CHECK(implemented(n));
    }
}

TEST_CASE(np_requests_are_local_but_checks_need_an_account) {
    const std::size_t before = np::live_requests();
    const int32_t req = np::sceNpCreateRequest();
    CHECK(req > 0);
    CHECK_EQ(np::live_requests(), before + 1);
    CHECK_EQ(np::sceNpSetTimeout(req, 1, 2, 3, 4, 5), PS4_OK);

    CHECK_EQ(np::sceNpCheckNpAvailabilityA(req, 1), np::kErrorNotSignedUp);  // as God of War
    CHECK_EQ(np::sceNpCheckNpAvailabilityA(req, 7), np::kErrorUserNotFound);
    np::NpOnlineId oid{};
    CHECK_EQ(np::sceNpCheckNpAvailability(req, &oid), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpCheckNpAvailability(req, nullptr), np::kErrorInvalidArgument);

    np::CheckPlusParameter plus{};
    plus.size = sizeof plus;
    plus.user_id = 1;
    plus.features = 1;
    uint8_t result[32] = {};
    CHECK_EQ(np::sceNpCheckPlus(req, &plus, result), np::kErrorNotSignedUp);
    plus.user_id = 7;
    CHECK_EQ(np::sceNpCheckPlus(req, &plus, result), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpCheckPlus(req, nullptr, result), np::kErrorInvalidArgument);
    for (uint8_t byte : result) CHECK_EQ(byte, uint8_t{0});

    CHECK_EQ(np::sceNpAbortRequest(req), PS4_OK);
    CHECK_EQ(np::sceNpCheckNpAvailabilityA(req, 1), np::kErrorAborted);
    CHECK_EQ(np::kErrorAborted, static_cast<int32_t>(0x80550012u));
    CHECK_EQ(np::sceNpDeleteRequest(req), PS4_OK);
    CHECK_EQ(np::live_requests(), before);
    CHECK_EQ(np::sceNpDeleteRequest(req), np::kErrorRequestNotFound);
    CHECK_EQ(np::sceNpAbortRequest(req), np::kErrorRequestNotFound);
    CHECK_EQ(np::sceNpSetTimeout(req, 0, 0, 0, 0, 0), np::kErrorRequestNotFound);
    CHECK_EQ(np::sceNpCheckPlus(req, &plus, result), np::kErrorRequestNotFound);
    CHECK_EQ(np::sceNpCheckNpAvailability(req, &oid), np::kErrorRequestNotFound);
    CHECK_EQ(np::kErrorRequestNotFound, static_cast<int32_t>(0x80550014u));
    for (const char* n : {"sceNpCreateRequest", "sceNpDeleteRequest", "sceNpAbortRequest", "sceNpSetTimeout",
                          "sceNpCheckNpAvailabilityA", "sceNpCheckNpAvailability", "sceNpCheckPlus"}) {
        CHECK(implemented(n));
    }
}

TEST_CASE(np_account_queries_the_user_has_no_psn_account) {
    uint64_t account = 0x1234;
    uint8_t buf[64] = {};
    int32_t status = 99;
    CHECK_EQ(np::sceNpGetAccountIdA(1, &account), np::kErrorNotSignedUp);  // as God of War
    CHECK_EQ(np::sceNpGetAccountIdA(7, &account), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetAccountIdA(1, nullptr), np::kErrorInvalidArgument);
    CHECK_EQ(account, uint64_t{0x1234});
    CHECK_EQ(np::sceNpGetAccountCountryA(1, buf), np::kErrorNotSignedUp);
    CHECK_EQ(np::sceNpGetAccountDateOfBirthA(1, buf), np::kErrorNotSignedUp);
    CHECK_EQ(np::sceNpGetAccountLanguageA(1, buf), np::kErrorNotSignedUp);
    CHECK_EQ(np::sceNpGetGamePresenceStatusA(1, &status), np::kErrorNotSignedUp);
    CHECK_EQ(np::sceNpGetNpId(1, buf), np::kErrorNotSignedUp);
    CHECK_EQ(np::sceNpGetAccountCountryA(7, buf), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetNpId(1, nullptr), np::kErrorInvalidArgument);

    np::NpOnlineId oid{};
    std::memcpy(oid.data, "someone", 7);
    CHECK_EQ(np::sceNpGetAccountId(&oid, &account), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetAccountCountry(&oid, buf), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetAccountDateOfBirth(&oid, buf), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetAccountLanguage(&oid, buf), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetGamePresenceStatus(&oid, &status), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetAccountId(nullptr, &account), np::kErrorInvalidArgument);

    int32_t user = 5;
    CHECK_EQ(np::sceNpGetUserIdByAccountId(0x1234, &user), np::kErrorUserNotFound);
    CHECK_EQ(np::sceNpGetUserIdByAccountId(0x1234, nullptr), np::kErrorInvalidArgument);
    CHECK_EQ(user, 5);
    CHECK_EQ(status, 99);
    for (uint8_t byte : buf) CHECK_EQ(byte, uint8_t{0});
    for (const char* n : {"sceNpGetAccountIdA", "sceNpGetAccountCountryA", "sceNpGetAccountDateOfBirthA",
                          "sceNpGetAccountLanguageA", "sceNpGetGamePresenceStatusA", "sceNpGetNpId",
                          "sceNpGetAccountId", "sceNpGetAccountCountry", "sceNpGetAccountDateOfBirth",
                          "sceNpGetAccountLanguage", "sceNpGetGamePresenceStatus", "sceNpGetUserIdByAccountId"}) {
        CHECK(implemented(n));
    }
}

// God of War's NpToolkit2: Initialize(pool, NULL), a handle, PrepareA(ctx, handle, NULL, cb, NULL),
// the handle deleted; on failure Terminate.
TEST_CASE(np_in_game_messages_prepare_but_cannot_send) {
    auto* cb = reinterpret_cast<np::NpCallback>(&dummy_callback);
    const int32_t ctx = np::sceNpInGameMessageInitialize(0x4000, nullptr);
    CHECK(ctx > 0);
    CHECK_EQ(np::in_game_message_pool_size(ctx), int64_t{0x4000});
    const int32_t handle = np::sceNpInGameMessageCreateHandle(ctx);
    CHECK(handle > 0);
    CHECK_EQ(np::sceNpInGameMessagePrepareA(ctx, handle, nullptr, cb, nullptr), PS4_OK);
    CHECK_EQ(np::sceNpInGameMessagePrepareA(ctx, handle, nullptr, nullptr, nullptr), np::kErrorIgmInvalidArgument);
    CHECK_EQ(np::kErrorIgmInvalidArgument, static_cast<int32_t>(0x80552B02u));
    CHECK_EQ(np::sceNpInGameMessageAbortHandle(ctx, handle), PS4_OK);
    CHECK_EQ(np::sceNpInGameMessageDeleteHandle(ctx, handle), PS4_OK);
    CHECK_EQ(np::sceNpInGameMessageDeleteHandle(ctx, handle), np::kErrorIgmHandleNotFound);
    CHECK_EQ(np::sceNpInGameMessageAbortHandle(ctx, handle), np::kErrorIgmHandleNotFound);
    CHECK_EQ(np::sceNpInGameMessagePrepareA(ctx, handle, nullptr, cb, nullptr), np::kErrorIgmHandleNotFound);
    CHECK_EQ(np::kErrorIgmHandleNotFound, static_cast<int32_t>(0x80552B05u));

    CHECK_EQ(np::sceNpInGameMessageSendDataA(ctx), np::kErrorIgmNotSignedIn);
    CHECK_EQ(np::kErrorIgmNotSignedIn, static_cast<int32_t>(0x80552B04u));
    uint8_t stats[32] = {};
    CHECK_THROWS_WITH(np::sceNpInGameMessageGetMemoryPoolStatistics(ctx, stats), "UNIMPLEMENTED");
    CHECK_EQ(np::sceNpInGameMessageGetMemoryPoolStatistics(ctx, nullptr), np::kErrorIgmInvalidArgument);

    CHECK_EQ(np::sceNpInGameMessageTerminate(ctx), PS4_OK);
    CHECK_EQ(np::in_game_message_pool_size(ctx), int64_t{-1});
    CHECK_EQ(np::sceNpInGameMessageTerminate(ctx), np::kErrorIgmLibContextNotFound);
    CHECK_EQ(np::kErrorIgmLibContextNotFound, static_cast<int32_t>(0x80552B03u));
    CHECK_EQ(np::sceNpInGameMessageCreateHandle(ctx), np::kErrorIgmLibContextNotFound);
    CHECK_EQ(np::sceNpInGameMessageDeleteHandle(ctx, 1), np::kErrorIgmLibContextNotFound);
    CHECK_EQ(np::sceNpInGameMessageAbortHandle(ctx, 1), np::kErrorIgmLibContextNotFound);
    CHECK_EQ(np::sceNpInGameMessagePrepareA(ctx, 1, nullptr, cb, nullptr), np::kErrorIgmLibContextNotFound);
    CHECK_EQ(np::sceNpInGameMessageSendDataA(ctx), np::kErrorIgmLibContextNotFound);
    CHECK_EQ(np::sceNpInGameMessageGetMemoryPoolStatistics(ctx, stats), np::kErrorIgmLibContextNotFound);
    for (const char* n : {"sceNpInGameMessageInitialize", "sceNpInGameMessageTerminate",
                          "sceNpInGameMessageCreateHandle", "sceNpInGameMessageDeleteHandle",
                          "sceNpInGameMessageAbortHandle", "sceNpInGameMessagePrepareA",
                          "sceNpInGameMessageSendDataA", "sceNpInGameMessageGetMemoryPoolStatistics"}) {
        CHECK(implemented(n));
    }
}

int main() { return tf::run_all(); }
