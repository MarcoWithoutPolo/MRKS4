#pragma once
// libSceRtc — clean-room native replacement for the real-time clock (current date and time,
// ticks, time zones and date formatting).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceRtc {}  // namespace ps4::libSceRtc

PS4_DECLARE_NID_TABLE(libSceRtc);
