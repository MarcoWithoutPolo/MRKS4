#pragma once
// libSceImeDialog — clean-room native replacement for the PS4's on-screen keyboard dialog: a
// title asks for a line of text (Bloodborne: the character's name) and polls until it is in.
//
// Here the keyboard is the PC's: sceImeDialogInit opens a small native window with a text field
// (pre-filled with the title's text), OK and Cancel; the status is "running" until it closes.
// PS4RL_IME_TEXT=<text> answers at once with that text instead (scripted runs, tests).
//
// Sources (facts only): the NID database for names and NIDs; the reference headers for the
// layout of the setting (96 bytes: max length at +36, text buffer at +40, title at +72; text
// is 16-bit characters) and of the result (16 bytes, end status 0 OK / 1 cancel / 2 aborted),
// and for the status values (0 none, 1 running, 2 finished).

#include <cstdint>
#include <string>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceImeDialog {

inline constexpr int32_t kStatusNone = 0, kStatusRunning = 1, kStatusFinished = 2;
inline constexpr int32_t kEndOk = 0, kEndCancel = 1, kEndAborted = 2;

struct Setting {
    uint32_t user_id;
    uint32_t type;
    uint64_t supported_languages;
    uint32_t enter_label;
    uint32_t input_method;
    void* filter;  ///< (guest function; not called)
    uint32_t option;
    uint32_t max_text_length;  ///< characters, without the terminating 0
    char16_t* input_text;      ///< in: the initial text; out: what was entered
    float x, y;
    uint32_t horizontal_alignment, vertical_alignment;
    const char16_t* placeholder;
    const char16_t* title;
    uint8_t reserved[16];
};
static_assert(sizeof(Setting) == 96);

struct Result {
    int32_t end_status;  ///< kEnd*
    uint8_t reserved[12];
};
static_assert(sizeof(Result) == 16);

PS4_API int32_t sceImeDialogInit(const Setting* setting, const void* extended);
PS4_API int32_t sceImeDialogGetStatus();
PS4_API int32_t sceImeDialogGetResult(Result* result);
PS4_API int32_t sceImeDialogAbort();
PS4_API int32_t sceImeDialogTerm();

}  // namespace ps4::libSceImeDialog

PS4_DECLARE_NID_TABLE(libSceImeDialog);
