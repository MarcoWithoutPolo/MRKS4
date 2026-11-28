#pragma once
// libSceFiber — clean-room native replacement for user-mode fibers (cooperative contexts a
// thread runs and switches between).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceFiber {}  // namespace ps4::libSceFiber

PS4_DECLARE_NID_TABLE(libSceFiber);
