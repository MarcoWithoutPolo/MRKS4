#pragma once
// libSceCommonDialog — clean-room native replacement for the system dialog framework that the
// message / error / save-data dialog libraries build on.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceCommonDialog {

/// Starts the dialog framework. A second call fails loudly (its PS4 error code is not
/// documented in our references; the title we test calls it once and ignores the result).
PS4_API int32_t sceCommonDialogInitialize();
/// True once sceCommonDialogInitialize succeeded.
PS4_API bool initialized();

}  // namespace ps4::libSceCommonDialog

PS4_DECLARE_NID_TABLE(libSceCommonDialog);
