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

int main() { return tf::run_all(); }
