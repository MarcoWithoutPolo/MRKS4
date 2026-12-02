// Tests for libSceSaveDataDialog (AGENTS.md §4): native API ps4::libSceSaveDataDialog::* and
// its NID table.

#include <cstring>

#include "ps4/libSceCommonDialog.h"
#include "ps4/libSceSaveDataDialog.h"
#include "test_framework.hpp"

namespace sd = ps4::libSceSaveDataDialog;

TEST_CASE(save_data_dialog_lifecycle_follows_the_common_dialog) {
    CHECK_EQ(sd::sceSaveDataDialogGetStatus(), sd::kStatusNone);  // sceSaveDataDialogGetStatus
    CHECK_EQ(sd::sceSaveDataDialogInitialize(), sd::kErrorNotSystemInitialized);  // no common dialog yet
    CHECK_EQ(sd::sceSaveDataDialogTerminate(), sd::kErrorNotInitialized);
    CHECK_EQ(ps4::libSceCommonDialog::sceCommonDialogInitialize(), PS4_OK);
    CHECK_EQ(sd::sceSaveDataDialogInitialize(), PS4_OK);  // sceSaveDataDialogInitialize
    CHECK_EQ(sd::sceSaveDataDialogInitialize(), sd::kErrorAlreadyInitialized);
    CHECK_EQ(sd::sceSaveDataDialogGetStatus(), sd::kStatusInitialized);
    CHECK_EQ(sd::sceSaveDataDialogUpdateStatus(), sd::kStatusInitialized);  // sceSaveDataDialogUpdateStatus
    CHECK_EQ(sd::sceSaveDataDialogTerminate(), PS4_OK);  // sceSaveDataDialogTerminate
    CHECK_EQ(sd::sceSaveDataDialogGetStatus(), sd::kStatusNone);
    CHECK_EQ(sd::sceSaveDataDialogInitialize(), PS4_OK);  // can start again
    CHECK_EQ(sd::sceSaveDataDialogTerminate(), PS4_OK);
    CHECK_EQ(static_cast<uint32_t>(sd::kErrorAlreadyInitialized), 0x80B80004u);
}

TEST_CASE(save_data_dialog_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceSaveDataDialog_nid_table(&count);
    CHECK(table != nullptr);
    CHECK(count >= 10);
    int implemented = 0;
    bool open_is_stub = false;
    for (std::size_t i = 0; i < count; ++i) {
        CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
        if (table[i].implemented) ++implemented;
        if (std::strcmp(table[i].name, "sceSaveDataDialogOpen") == 0) open_is_stub = !table[i].implemented;
    }
    CHECK_EQ(implemented, 4);
    CHECK(open_is_stub);  // what a dialog does without a system UI is still open
}

int main() { return tf::run_all(); }
