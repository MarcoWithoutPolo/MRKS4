// Tests for libSceSaveData (AGENTS.md §4): native API ps4::libSceSaveData::*.

#include <cstring>
#include <stdexcept>

#include "ps4/libSceSaveData.h"
#include "test_framework.hpp"

namespace sd = ps4::libSceSaveData;

TEST_CASE(sceSaveDataInitialize3_and_sceSaveDataTerminate) {
    CHECK(!sd::initialized());
    CHECK_THROWS_WITH(sd::sceSaveDataTerminate(), "without initialization");
    CHECK_EQ(sd::sceSaveDataInitialize3(nullptr), PS4_OK);
    CHECK(sd::initialized());
    CHECK_THROWS_WITH(sd::sceSaveDataInitialize3(nullptr), "already initialized");
    CHECK_EQ(sd::sceSaveDataTerminate(), PS4_OK);
    CHECK(!sd::initialized());
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceSaveData_nid_table(&count);
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) implemented += table[i].implemented ? 1 : 0;
    CHECK_EQ(implemented, 2);
}

int main() { return tf::run_all(); }
