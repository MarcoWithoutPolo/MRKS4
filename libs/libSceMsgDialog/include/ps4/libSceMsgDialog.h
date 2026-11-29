#pragma once
// libSceMsgDialog — clean-room native replacement for the system message dialog (a message,
// a yes/no question or a progress bar shown over the title).
//
// The library's lifecycle is modelled: Initialize, status queries, Terminate. Opening a dialog
// is not: what a system dialog should do with no system UI (log it, answer it, show a window)
// is still open, so sceMsgDialogOpen stays a loud stub and a title that opens one stops there.
//
// Status values: SceCommonDialogStatus (the reference headers). Error codes:
// SCE_COMMON_DIALOG_ERROR_* from psdevwiki's error-code table (docs/np_offline.md names it).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceMsgDialog {

inline constexpr int32_t kStatusNone = 0, kStatusInitialized = 1, kStatusRunning = 2, kStatusFinished = 3;

inline constexpr int32_t kErrorNotSystemInitialized = static_cast<int32_t>(0x80B80001u);
inline constexpr int32_t kErrorNotInitialized = static_cast<int32_t>(0x80B80003u);
inline constexpr int32_t kErrorAlreadyInitialized = static_cast<int32_t>(0x80B80004u);

/// Starts the message dialog. kErrorNotSystemInitialized before sceCommonDialogInitialize,
/// kErrorAlreadyInitialized when it was started already.
PS4_API int32_t sceMsgDialogInitialize();
/// kStatusNone before Initialize (and after Terminate), else kStatusInitialized: no dialog is
/// ever running, since none can be opened yet.
PS4_API int32_t sceMsgDialogGetStatus();
/// Advances a running dialog and returns the status: with none running, the same as GetStatus.
PS4_API int32_t sceMsgDialogUpdateStatus();
/// Stops the message dialog. kErrorNotInitialized when it was not started.
PS4_API int32_t sceMsgDialogTerminate();

}  // namespace ps4::libSceMsgDialog

PS4_DECLARE_NID_TABLE(libSceMsgDialog);
