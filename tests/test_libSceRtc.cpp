// Tests for libSceRtc (AGENTS.md §4): native API ps4::libSceRtc::* and its NID table.

#include <cstring>

#include "ps4/libSceRtc.h"
#include "test_framework.hpp"

TEST_CASE(rtc_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceRtc_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{37});  // libSceRtc NIDs in dynlib.xml
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
