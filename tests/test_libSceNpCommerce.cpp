// Tests for libSceNpCommerce (AGENTS.md §4): native API ps4::libSceNpCommerce::* and its NID table.

#include <cstring>
#include <stdexcept>

#include "ps4/libSceNpCommerce.h"
#include "test_framework.hpp"

namespace commerce = ps4::libSceNpCommerce;

namespace {
bool implemented(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpCommerce_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return table[i].implemented;
    }
    return false;
}

bool throws(int32_t (*fn)()) {
    try {
        fn();
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}
}  // namespace

TEST_CASE(commerce_dialog_starts_and_stops) {
    CHECK(!commerce::dialog_initialized());
    CHECK(throws(&commerce::sceNpCommerceDialogTerminate));
    CHECK_EQ(commerce::sceNpCommerceDialogInitialize(), PS4_OK);
    CHECK(commerce::dialog_initialized());
    CHECK(throws(&commerce::sceNpCommerceDialogInitialize));
    CHECK_EQ(commerce::sceNpCommerceDialogTerminate(), PS4_OK);
    CHECK(!commerce::dialog_initialized());
    CHECK(implemented("sceNpCommerceDialogInitialize"));
    CHECK(implemented("sceNpCommerceDialogTerminate"));
    CHECK(!implemented("sceNpCommerceDialogOpen"));  // how it ends without PSN is not documented
}

TEST_CASE(commerce_store_icon_is_recorded) {
    CHECK(!commerce::store_icon().shown);
    CHECK_EQ(commerce::sceNpCommerceShowPsStoreIcon(2), PS4_OK);
    CHECK(commerce::store_icon().shown);
    CHECK_EQ(commerce::store_icon().position, 2);
    CHECK_EQ(commerce::sceNpCommerceHidePsStoreIcon(), PS4_OK);
    CHECK(!commerce::store_icon().shown);
    CHECK(implemented("sceNpCommerceShowPsStoreIcon"));
    CHECK(implemented("sceNpCommerceHidePsStoreIcon"));
}

TEST_CASE(commerce_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNpCommerce_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{9});  // dynlib.xml (9) + docs/nids_extra.csv lines for libSceNpCommerce (0)
    for (std::size_t i = 0; i < count; ++i) CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
}

int main() { return tf::run_all(); }
