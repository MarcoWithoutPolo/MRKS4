#pragma once
// libSceAudio3d — clean-room native replacement for 3D audio (a bed of speaker channels plus
// positioned audio objects, rendered to the system's audio output).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceAudio3d {}  // namespace ps4::libSceAudio3d

PS4_DECLARE_NID_TABLE(libSceAudio3d);
