// Tests for libSceMsgDialog (AGENTS.md §4): native API ps4::libSceMsgDialog::* and its NID table.

#include <cstring>

#include "ps4/libSceMsgDialog.h"
#include "test_framework.hpp"

TEST_CASE(msg_dialog_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceMsgDialog_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{10});  // libSceMsgDialog NIDs in dynlib.xml
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
