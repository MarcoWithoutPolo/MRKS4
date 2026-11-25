#pragma once
// libSceSaveData — clean-room native replacement for the save-data service.
//
// Functions are added as titles reach them; layouts come from the documented structures and
// from how titles call them. The save-data error codes are not in our references, so misuse
// whose PS4 error code we would have to guess fails loudly.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceSaveData {

/// Starts the service (titles pass NULL params). A second call before Terminate throws.
PS4_API int32_t sceSaveDataInitialize3(const void* params);
/// Stops the service. Throws if it was not initialized.
PS4_API int32_t sceSaveDataTerminate();
PS4_API bool initialized();

}  // namespace ps4::libSceSaveData

PS4_DECLARE_NID_TABLE(libSceSaveData);
