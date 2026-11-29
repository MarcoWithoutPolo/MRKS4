#pragma once
// libSceNpScore — clean-room native replacement for NP score ranking (per-title leaderboards kept on PSN servers).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpScore {}  // namespace ps4::libSceNpScore

PS4_DECLARE_NID_TABLE(libSceNpScore);
