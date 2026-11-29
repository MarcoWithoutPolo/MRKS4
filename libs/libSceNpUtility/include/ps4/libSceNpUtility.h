#pragma once
// libSceNpUtility — clean-room native replacement for NP utilities (word filter, bandwidth test and online-ID lookup on PSN).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpUtility {}  // namespace ps4::libSceNpUtility

PS4_DECLARE_NID_TABLE(libSceNpUtility);
