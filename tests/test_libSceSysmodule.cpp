// Tests for libSceSysmodule (AGENTS.md §4): native API ps4::libSceSysmodule::*.

#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceSysmodule.h"
#include "test_framework.hpp"

namespace sm = ps4::libSceSysmodule;

namespace {
const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceSysmodule_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}
}  // namespace

TEST_CASE(sceSysmoduleLoadModule_and_sceSysmoduleUnloadModule_count_references) {
    constexpr uint32_t kId = 0x00A4;
    CHECK_EQ(sm::load_count(kId), 0u);
    CHECK_EQ(sm::sceSysmoduleIsLoaded(kId), sm::kErrorUnloaded);  // sceSysmoduleIsLoaded
    CHECK_EQ(sm::sceSysmoduleLoadModule(kId), PS4_OK);
    CHECK_EQ(sm::sceSysmoduleIsLoaded(kId), PS4_OK);
    CHECK_EQ(sm::sceSysmoduleLoadModule(kId), PS4_OK);  // loading twice is fine
    CHECK_EQ(sm::load_count(kId), 2u);
    CHECK_EQ(sm::sceSysmoduleUnloadModule(kId), PS4_OK);
    CHECK_EQ(sm::load_count(kId), 1u);
    CHECK_EQ(sm::sceSysmoduleUnloadModule(kId), PS4_OK);
    CHECK_EQ(sm::load_count(kId), 0u);
    CHECK_EQ(sm::sceSysmoduleIsLoaded(kId), sm::kErrorUnloaded);
    // Unloading what was never loaded is a title bug we cannot answer faithfully: loud.
    CHECK_THROWS_WITH(sm::sceSysmoduleUnloadModule(kId), "system module 0x00a4 was never loaded");

    for (const char* n : {"sceSysmoduleLoadModule", "sceSysmoduleUnloadModule", "sceSysmoduleIsLoaded"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
}

int main() { return tf::run_all(); }
