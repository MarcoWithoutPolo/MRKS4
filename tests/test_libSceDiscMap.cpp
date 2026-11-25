// Tests for libSceDiscMap (AGENTS.md §4): native API ps4::libSceDiscMap::*.

#include <cstring>
#include <stdexcept>

#include "ps4/libSceDiscMap.h"
#include "test_framework.hpp"

namespace dm = ps4::libSceDiscMap;

TEST_CASE(sceDiscMapIsRequestOnHDD_everything_is_installed) {
    int32_t on_hdd = -1;
    CHECK_EQ(dm::sceDiscMapIsRequestOnHDD("/app0/data.bin", 0x1000, 0x8000, &on_hdd), PS4_OK);
    CHECK_EQ(on_hdd, 1);
    CHECK_THROWS_WITH(dm::sceDiscMapIsRequestOnHDD(nullptr, 0, 0, &on_hdd), "null argument");
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceDiscMap_nid_table(&count);
    bool found = false;
    for (std::size_t i = 0; i < count; ++i) {
        found = found || (std::strcmp(table[i].name, "sceDiscMapIsRequestOnHDD") == 0 && table[i].implemented);
    }
    CHECK(found);
}

int main() { return tf::run_all(); }
