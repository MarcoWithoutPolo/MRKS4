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

int main() { return tf::run_all(); }
