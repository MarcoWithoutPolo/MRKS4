#pragma once
// libSceSaveDataDialog — clean-room native replacement for the system save-data dialog (the
// list of save slots, "saving...", "overwrite?" and "corrupted" notices shown over the title).
//
// As for libSceMsgDialog, the lifecycle is modelled (Initialize, status, Terminate) and opening
// a dialog is not: what a system dialog does with no system UI is still an open question, so
// sceSaveDataDialogOpen stays a loud stub and a title that opens one stops there.
//
// Status values: SceCommonDialogStatus (the reference headers). Error codes: the common dialog
// family's SCE_COMMON_DIALOG_ERROR_* from psdevwiki's error-code table (the table has no
// save-data-dialog codes of its own).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceSaveDataDialog {

inline constexpr int32_t kStatusNone = 0, kStatusInitialized = 1, kStatusRunning = 2, kStatusFinished = 3;

inline constexpr int32_t kErrorNotSystemInitialized = static_cast<int32_t>(0x80B80001u);
inline constexpr int32_t kErrorNotInitialized = static_cast<int32_t>(0x80B80003u);
inline constexpr int32_t kErrorAlreadyInitialized = static_cast<int32_t>(0x80B80004u);

/// Starts the save-data dialog. kErrorNotSystemInitialized before sceCommonDialogInitialize,
/// kErrorAlreadyInitialized when it was started already.
PS4_API int32_t sceSaveDataDialogInitialize();
/// kStatusNone before Initialize (and after Terminate), else kStatusInitialized: no dialog is
/// ever running, since none can be opened yet.
PS4_API int32_t sceSaveDataDialogGetStatus();
/// Advances a running dialog and returns the status: with none running, the same as GetStatus.
PS4_API int32_t sceSaveDataDialogUpdateStatus();
/// Stops the save-data dialog. kErrorNotInitialized when it was not started.
PS4_API int32_t sceSaveDataDialogTerminate();

}  // namespace ps4::libSceSaveDataDialog

PS4_DECLARE_NID_TABLE(libSceSaveDataDialog);
