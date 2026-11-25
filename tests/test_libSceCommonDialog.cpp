// Tests for libSceCommonDialog (AGENTS.md §4): native API ps4::libSceCommonDialog::*.

#include <cstring>
#include <stdexcept>

#include "ps4/libSceCommonDialog.h"
#include "test_framework.hpp"

namespace cd = ps4::libSceCommonDialog;

TEST_CASE(sceCommonDialogInitialize_once) {
    CHECK(!cd::initialized());
    CHECK_EQ(cd::sceCommonDialogInitialize(), PS4_OK);
    CHECK(cd::initialized());
    CHECK_THROWS_WITH(cd::sceCommonDialogInitialize(), "called twice");
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceCommonDialog_nid_table(&count);
    bool found = false;
    for (std::size_t i = 0; i < count; ++i) {
        found = found || (std::strcmp(table[i].name, "sceCommonDialogInitialize") == 0 && table[i].implemented);
    }
    CHECK(found);
}

int main() { return tf::run_all(); }
