// Tests for libSceLibcInternal (AGENTS.md §4): native API ps4::libSceLibcInternal::*.

#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceLibcInternal.h"
#include "test_framework.hpp"

namespace li = ps4::libSceLibcInternal;

TEST_CASE(sceLibcHeapGetTraceInfo_reports_tracing_off) {
    li::HeapTraceInfo info{32, 1, 0xFFFFFFFFu, 0x1111, 0x2222};  // as the caller pre-fills, plus junk
    CHECK_EQ(li::sceLibcHeapGetTraceInfo(&info), PS4_OK);
    CHECK_EQ(info.size, std::uint64_t{32});  // caller-owned fields are kept
    CHECK_EQ(info.version, 1u);
    CHECK_EQ(info.flags, 0u);
    CHECK_EQ(info.address0, std::uint64_t{0});
    CHECK_EQ(info.address1, std::uint64_t{0});

    li::HeapTraceInfo small{16, 1, 0, 0, 0};
    CHECK_THROWS_WITH(li::sceLibcHeapGetTraceInfo(&small), "smaller than the 32-byte structure");
    CHECK_THROWS_WITH(li::sceLibcHeapGetTraceInfo(nullptr), "null info");

    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceLibcInternal_nid_table(&count);
    bool found = false;
    for (std::size_t i = 0; i < count; ++i) {
        found = found || (std::strcmp(table[i].nid, "NWtTN10cJzE") == 0 && table[i].implemented);
    }
    CHECK(found);
}

TEST_CASE(Need_sceLibcInternal_is_a_data_export) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceLibcInternal_nid_table(&count);
    const ps4::NidEntry* e = nullptr;
    for (std::size_t i = 0; i < count; ++i) {
        if (std::string(table[i].nid) == "ZT4ODD2Ts9o") e = &table[i];
    }
    CHECK(e != nullptr);
    if (e == nullptr) return;
    CHECK_EQ(std::string(e->name), std::string("Need_sceLibcInternal"));
    CHECK(e->implemented);
    CHECK(e->address == static_cast<void*>(&ps4_Need_sceLibcInternal));
    CHECK_EQ(ps4_Need_sceLibcInternal, int64_t{0});
}

int main() { return tf::run_all(); }
