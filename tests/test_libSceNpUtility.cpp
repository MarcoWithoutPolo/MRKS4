// Tests for libSceNpUtility (AGENTS.md §4): native API ps4::libSceNpUtility::* and its NID table.

#include <cstring>

#include "ps4/libSceNpUtility.h"
#include "test_framework.hpp"

namespace util = ps4::libSceNpUtility;

namespace {
bool implemented(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpUtility_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return table[i].implemented;
    }
    return false;
}
}  // namespace

TEST_CASE(utility_title_contexts_the_user_has_no_psn_account) {
    CHECK_EQ(util::sceNpWordFilterCreateTitleCtxA(1), util::kErrorNotSignedUp);
    CHECK_EQ(util::kErrorNotSignedUp, static_cast<int32_t>(0x8055000Au));
    CHECK_EQ(util::sceNpWordFilterCreateTitleCtxA(7), util::kErrorUserNotFound);
    CHECK_EQ(util::kErrorUserNotFound, static_cast<int32_t>(0x80550007u));
    CHECK_EQ(util::sceNpWordFilterCreateTitleCtx(), util::kErrorNotSignedUp);
    CHECK_EQ(util::sceNpLookupCreateTitleCtx(), util::kErrorNotSignedUp);
    for (const char* n : {"sceNpWordFilterCreateTitleCtxA", "sceNpWordFilterCreateTitleCtx", "sceNpLookupCreateTitleCtx"}) {
        CHECK(implemented(n));
    }
    CHECK(!implemented("sceNpWordFilterCreateRequest"));  // stays loud: no documented "invalid id" code
}

TEST_CASE(utility_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpUtility_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{26});  // dynlib.xml (25) + docs/nids_extra.csv lines for libSceNpUtility (1)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
