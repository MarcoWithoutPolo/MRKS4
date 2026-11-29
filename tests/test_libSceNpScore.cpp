// Tests for libSceNpScore (AGENTS.md §4): native API ps4::libSceNpScore::* and its NID table.

#include <cstring>

#include "ps4/libSceNpScore.h"
#include "test_framework.hpp"

TEST_CASE(score_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpScore_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{38});  // dynlib.xml (28) + docs/nids_extra.csv lines for libSceNpScore (10)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
