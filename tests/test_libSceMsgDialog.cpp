// Tests for libSceMsgDialog (AGENTS.md §4): native API ps4::libSceMsgDialog::* and its NID table.

#include <cstring>

#include "ps4/libSceCommonDialog.h"
#include "ps4/libSceMsgDialog.h"
#include "test_framework.hpp"

namespace md = ps4::libSceMsgDialog;

TEST_CASE(msg_dialog_lifecycle_follows_the_common_dialog) {
    // God of War asks for the status before anything is initialized.
    CHECK_EQ(md::sceMsgDialogGetStatus(), md::kStatusNone);  // sceMsgDialogGetStatus
    CHECK_EQ(md::sceMsgDialogInitialize(), md::kErrorNotSystemInitialized);  // no common dialog yet
    CHECK_EQ(md::sceMsgDialogTerminate(), md::kErrorNotInitialized);
    CHECK_EQ(ps4::libSceCommonDialog::sceCommonDialogInitialize(), PS4_OK);
    CHECK_EQ(md::sceMsgDialogInitialize(), PS4_OK);  // sceMsgDialogInitialize
    CHECK_EQ(md::sceMsgDialogInitialize(), md::kErrorAlreadyInitialized);
    CHECK_EQ(md::sceMsgDialogGetStatus(), md::kStatusInitialized);
    CHECK_EQ(md::sceMsgDialogUpdateStatus(), md::kStatusInitialized);  // sceMsgDialogUpdateStatus
    CHECK_EQ(md::sceMsgDialogTerminate(), PS4_OK);  // sceMsgDialogTerminate
    CHECK_EQ(md::sceMsgDialogGetStatus(), md::kStatusNone);
    CHECK_EQ(md::sceMsgDialogUpdateStatus(), md::kStatusNone);
    CHECK_EQ(md::sceMsgDialogInitialize(), PS4_OK);  // can start again
    CHECK_EQ(md::sceMsgDialogTerminate(), PS4_OK);
}

TEST_CASE(msg_dialog_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceMsgDialog_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{10});  // libSceMsgDialog NIDs in dynlib.xml
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) {
        CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
        if (table[i].implemented) ++implemented;
    }
    CHECK_EQ(implemented, 4);  // the open / result / progress-bar functions stay loud stubs
}

int main() { return tf::run_all(); }
