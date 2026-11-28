// Tests for libSceShareUtility (AGENTS.md §4): native API ps4::libSceShareUtility::* and its NID table.

#include <cstring>
#include <string>

#include "ps4/libSceShareUtility.h"
#include "test_framework.hpp"

TEST_CASE(share_utility_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceShareUtility_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{4});  // the libSceShareUtility lines in docs/nids_extra.csv
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
