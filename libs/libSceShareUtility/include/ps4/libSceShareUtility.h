#pragma once
// libSceShareUtility — clean-room native replacement for the share utility (the system share
// menu: screenshots, video clips, broadcasting).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceShareUtility {}  // namespace ps4::libSceShareUtility

PS4_DECLARE_NID_TABLE(libSceShareUtility);
