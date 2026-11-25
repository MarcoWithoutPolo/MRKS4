// Tests for libSceDiscMap (AGENTS.md §4): native API ps4::libSceDiscMap::*.

#include <cstdint>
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

TEST_CASE(nid_fJgP_wqifno_package_location_is_not_supported) {
    // Fios2 pre-fills the outputs with its "unknown" marker and keeps it when the call fails.
    constexpr std::uint64_t kUnknown = 0x7FFFFFFFFFFFFFFFull;
    std::uint64_t location = kUnknown, lba = kUnknown, blocks = 7;
    CHECK_EQ(dm::package_location("/app0/data.bin", 0, 0x10000, &location, &lba, &blocks),
             int32_t{static_cast<int32_t>(0x8002002Du)});  // SCE_KERNEL_ERROR_EOPNOTSUPP
    CHECK_EQ(location, kUnknown);
    CHECK_EQ(lba, kUnknown);
    CHECK_EQ(blocks, std::uint64_t{7});
    CHECK_THROWS_WITH(dm::package_location("/app0/x", 0, 0, nullptr, &lba, &blocks), "null argument");
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceDiscMap_nid_table(&count);
    bool found = false;
    for (std::size_t i = 0; i < count; ++i) {  // registered as nid_fJgP+wqifno
        found = found || (std::strcmp(table[i].nid, "fJgP+wqifno") == 0 && table[i].implemented &&
                          std::strcmp(table[i].export_name, "ps4_nid_fJgP_Pwqifno") == 0);
    }
    CHECK(found);
}

int main() { return tf::run_all(); }
