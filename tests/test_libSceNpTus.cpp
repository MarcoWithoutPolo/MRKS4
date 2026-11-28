// Tests for libSceNpTus (AGENTS.md §4): native API ps4::libSceNpTus::* and its NID table.

#include <cstring>
#include <string>

#include "ps4/libSceNpTus.h"
#include "test_framework.hpp"

TEST_CASE(tus_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpTus_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{89});  // dynlib.xml (60) + docs/nids_extra.csv lines for libSceNpTus (29)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
