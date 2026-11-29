// Tests for libSceNpAuth (AGENTS.md §4): native API ps4::libSceNpAuth::* and its NID table.

#include <cstring>

#include "ps4/libSceNpAuth.h"
#include "test_framework.hpp"

TEST_CASE(auth_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpAuth_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{10});  // dynlib.xml (8) + docs/nids_extra.csv lines for libSceNpAuth (2)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
