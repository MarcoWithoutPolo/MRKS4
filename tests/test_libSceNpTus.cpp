// Tests for libSceNpTus (AGENTS.md §4): native API ps4::libSceNpTus::* and its NID table.

#include <cstring>
#include <string>

#include "ps4/libSceNpTus.h"
#include "test_framework.hpp"

namespace tus = ps4::libSceNpTus;

namespace {
const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpTus_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}
}  // namespace

TEST_CASE(sceNpTusSetThreadParam_is_recorded) {
    CHECK_EQ(tus::sceNpTusSetThreadParam(0x2BC, 0x60), PS4_OK);  // as God of War
    const tus::ThreadParam p = tus::thread_param();
    CHECK_EQ(p.priority, 0x2BC);
    CHECK_EQ(p.cpu_affinity_mask, uint64_t{0x60});
    const ps4::NidEntry* e = find_entry("sceNpTusSetThreadParam");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(sceNpTssCreateNpTitleCtxA_the_user_has_no_psn_account) {
    CHECK_EQ(tus::sceNpTssCreateNpTitleCtxA(0, 1), tus::kErrorNotSignedUp);  // what God of War checks for
    CHECK_EQ(tus::kErrorNotSignedUp, static_cast<int32_t>(0x8055000Au));
    CHECK_EQ(tus::sceNpTssCreateNpTitleCtxA(0, 7), tus::kErrorUserNotFound);
    const ps4::NidEntry* e = find_entry("sceNpTssCreateNpTitleCtxA");
    CHECK(e != nullptr && e->implemented);
}

TEST_CASE(tus_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpTus_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{95});  // dynlib.xml (60) + docs/nids_extra.csv lines for libSceNpTus (35)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
