// Tests for libSceAppContentUtil (AGENTS.md §4): native API ps4::libSceAppContentUtil::*.

#include <cstring>
#include <stdexcept>

#include "ps4/libSceAppContentUtil.h"
#include "test_framework.hpp"

namespace ac = ps4::libSceAppContentUtil;

namespace {
const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceAppContentUtil_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}
}  // namespace

TEST_CASE(sceAppContentInitialize_reports_a_normal_boot) {
    CHECK(!ac::initialized());
    ac::InitParam init{};
    ac::BootParam boot;
    std::memset(&boot, 0xAB, sizeof boot);  // everything must be written
    CHECK_EQ(ac::sceAppContentInitialize(&init, &boot), PS4_OK);
    CHECK(ac::initialized());
    CHECK_EQ(boot.attr, 0u);
    const auto* bytes = reinterpret_cast<const unsigned char*>(&boot);
    bool all_zero = true;
    for (std::size_t i = 0; i < sizeof boot; ++i) all_zero = all_zero && bytes[i] == 0;
    CHECK(all_zero);
    CHECK_EQ(ac::sceAppContentInitialize(&init, &boot), PS4_OK);  // a second call is harmless

    CHECK_THROWS_WITH(ac::sceAppContentInitialize(nullptr, &boot), "null init or boot parameter");
    CHECK_THROWS_WITH(ac::sceAppContentInitialize(&init, nullptr), "null init or boot parameter");

    const ps4::NidEntry* e = find_entry("sceAppContentInitialize");
    CHECK(e != nullptr && e->implemented);
}

int main() { return tf::run_all(); }
