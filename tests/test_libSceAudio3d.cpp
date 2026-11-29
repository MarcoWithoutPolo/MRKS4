// Tests for libSceAudio3d (AGENTS.md §4): native API ps4::libSceAudio3d::* and its NID table.

#include <cstring>
#include <string>

#include "ps4/libSceAudio3d.h"
#include "test_framework.hpp"

TEST_CASE(audio3d_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceAudio3d_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{21});  // dynlib.xml + docs/nids_extra.csv lines for libSceAudio3d
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
