// Tests for libSceShareUtility (AGENTS.md §4): native API ps4::libSceShareUtility::* and its NID table.

#include <cstring>
#include <string>

#include "ps4/libSceShareUtility.h"
#include "test_framework.hpp"

namespace su = ps4::libSceShareUtility;

namespace {
const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceShareUtility_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}
}  // namespace

TEST_CASE(share_utility_set_up_is_recorded) {
    CHECK(!su::initialized() && !su::advance_initialized());
    // God of War's start-up sequence.
    CHECK_EQ(su::sceShareUtilityInitializeEx2(1, 0x20000, 0x2FF, 0x40), PS4_OK);      // sceShareUtilityInitializeEx2
    CHECK_EQ(su::sceShareUtilityAdvanceInitialize(2, 0x20000, 0x2BC, 0x40), PS4_OK);  // sceShareUtilityAdvanceInitialize
    const char meta[] = "{\"title\":\"x\"}";
    CHECK_EQ(su::sceShareUtilityAdvanceSetUploadContentData(meta, sizeof meta - 1), PS4_OK);
    CHECK(su::initialized() && su::advance_initialized());
    const su::SetupCall init = su::initialize_args();
    CHECK(init.args[0] == 1 && init.args[1] == 0x20000 && init.args[2] == 0x2FF && init.args[3] == 0x40);
    const su::SetupCall adv = su::advance_initialize_args();
    CHECK(adv.args[0] == 2 && adv.args[2] == 0x2BC);
    const auto data = su::upload_content_data();
    CHECK_EQ(std::string(data.begin(), data.end()), std::string(meta));
    CHECK_THROWS_WITH(su::sceShareUtilityAdvanceSetUploadContentData(nullptr, 4), "null data");
    for (const char* n : {"sceShareUtilityInitializeEx2", "sceShareUtilityAdvanceInitialize",
                          "sceShareUtilityAdvanceSetUploadContentData"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
    const ps4::NidEntry* open = find_entry("sceShareUtilityOpenShareMenuDefault");
    CHECK(open != nullptr && !open->implemented);  // no system share menu: loud stub
}

TEST_CASE(share_utility_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceShareUtility_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{4});  // the libSceShareUtility lines in docs/nids_extra.csv
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
