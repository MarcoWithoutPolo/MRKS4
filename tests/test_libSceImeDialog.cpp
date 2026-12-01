// Tests for libSceImeDialog (AGENTS.md §4): native API ps4::libSceImeDialog::* and its NID table.
// The keyboard window is not opened: PS4RL_IME_TEXT answers the dialog.

#include <cstdlib>
#include <string>

#include "ps4/libSceImeDialog.h"
#include "test_framework.hpp"

namespace ime = ps4::libSceImeDialog;

namespace {
void set_answer(const char* text) {
#if defined(_WIN32)
    _putenv_s("PS4RL_IME_TEXT", text);
#else
    setenv("PS4RL_IME_TEXT", text, 1);
#endif
}
}  // namespace

TEST_CASE(ime_dialog_returns_the_entered_text) {
    set_answer("Hunter of Yharnam");
    char16_t buffer[11] = u"Old";
    ime::Setting s{};
    s.user_id = 1;
    s.max_text_length = 10;
    s.input_text = buffer;
    CHECK_EQ(ime::sceImeDialogGetStatus(), ime::kStatusNone);  // sceImeDialogGetStatus
    CHECK_EQ(ime::sceImeDialogInit(&s, nullptr), PS4_OK);      // sceImeDialogInit
    CHECK_EQ(ime::sceImeDialogGetStatus(), ime::kStatusFinished);
    CHECK(std::u16string(buffer) == u"Hunter of ");  // cut to the maximum length
    ime::Result r{};
    CHECK_EQ(ime::sceImeDialogGetResult(&r), PS4_OK);  // sceImeDialogGetResult
    CHECK_EQ(r.end_status, ime::kEndOk);
    CHECK_THROWS_WITH(ime::sceImeDialogInit(&s, nullptr), "already open");
    CHECK_EQ(ime::sceImeDialogTerm(), PS4_OK);  // sceImeDialogTerm
    CHECK_EQ(ime::sceImeDialogGetStatus(), ime::kStatusNone);
    CHECK_THROWS_WITH(ime::sceImeDialogGetResult(&r), "has not finished");
    CHECK_EQ(ime::sceImeDialogAbort(), PS4_OK);  // sceImeDialogAbort (nothing open: no effect)
    s.max_text_length = 0;
    CHECK_THROWS_WITH(ime::sceImeDialogInit(&s, nullptr), "maximum text length 0");
    set_answer("");
}

TEST_CASE(ime_dialog_nid_table) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceImeDialog_nid_table(&count);
    CHECK(table != nullptr);
    CHECK(count >= 5);
}

int main() { return tf::run_all(); }
