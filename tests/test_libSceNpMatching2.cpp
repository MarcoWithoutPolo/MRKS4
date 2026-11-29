// Tests for libSceNpMatching2 (AGENTS.md §4): native API ps4::libSceNpMatching2::* and its NID table.

#include <cstring>

#include "ps4/libSceNpMatching2.h"
#include "test_framework.hpp"

TEST_CASE(matching2_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpMatching2_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{55});  // dynlib.xml (49) + docs/nids_extra.csv lines for libSceNpMatching2 (6)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
