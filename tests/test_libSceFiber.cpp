// Tests for libSceFiber (AGENTS.md §4): native API ps4::libSceFiber::* and its NID table.

#include <cstring>
#include <string>

#include "ps4/libSceFiber.h"
#include "test_framework.hpp"

TEST_CASE(fiber_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceFiber_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{15});  // libSceFiber NIDs in dynlib.xml
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
