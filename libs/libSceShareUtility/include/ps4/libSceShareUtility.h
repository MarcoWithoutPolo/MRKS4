#pragma once
// libSceShareUtility — clean-room native replacement for the share utility (the system share
// menu: screenshots, video clips, broadcasting).
//
// A relinked title has no system share menu. Setting the utility up works (titles do it at
// start-up and only check the result); the calls are recorded. Opening the share menu is
// not modelled and fails loudly. The meaning of the set-up arguments is not documented in
// our references, so they are kept as the title passed them (God of War:
// InitializeEx2(1, 0x20000, 0x2FF, 0x40), AdvanceInitialize(2, 0x20000, 0x2BC, 0x40)).

#include <cstdint>
#include <vector>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceShareUtility {

struct SetupCall {
    uint32_t args[4];
};

PS4_API int32_t sceShareUtilityInitializeEx2(uint32_t a, uint32_t b, uint32_t c, uint32_t d);
PS4_API int32_t sceShareUtilityAdvanceInitialize(uint32_t a, uint32_t b, uint32_t c, uint32_t d);
/// Keeps a copy of the `size` bytes of upload metadata. Throws on null data with a size.
PS4_API int32_t sceShareUtilityAdvanceSetUploadContentData(const void* data, uint32_t size);

/// What the title set up (tests, diagnostics). initialized() is false until InitializeEx2.
PS4_API bool initialized();
PS4_API SetupCall initialize_args();
PS4_API bool advance_initialized();
PS4_API SetupCall advance_initialize_args();
PS4_API std::vector<uint8_t> upload_content_data();

}  // namespace ps4::libSceShareUtility

PS4_DECLARE_NID_TABLE(libSceShareUtility);
