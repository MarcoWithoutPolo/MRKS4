#pragma once
// libSceNpManager — clean-room native replacement for the PlayStation Network manager.
//
// A relinked title runs without PSN. Functions are added as titles reach them; layouts come
// from how titles call them.

#include <cstdint>
#include <string>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpManager {

/// The title's PSN title ID ("CUSA12345_00": 12 characters, NUL, padding).
struct NpTitleId {
    char id[13];
    uint8_t padding[3];
};
static_assert(sizeof(NpTitleId) == 16);
/// The title's PSN secret (opaque).
struct NpTitleSecret {
    uint8_t data[128];
};

/// Records the title's PSN identity (nothing is sent anywhere). Throws on null arguments
/// or an unterminated ID.
PS4_API int32_t sceNpSetNpTitleId(const NpTitleId* title_id, const NpTitleSecret* secret);
/// The ID recorded by sceNpSetNpTitleId ("" before).
PS4_API std::string np_title_id();

}  // namespace ps4::libSceNpManager

PS4_DECLARE_NID_TABLE(libSceNpManager);
