#pragma once
// libSceNpWebApi — clean-room native replacement for the NP Web API (REST calls to PSN services and their push events).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpWebApi {}  // namespace ps4::libSceNpWebApi

PS4_DECLARE_NID_TABLE(libSceNpWebApi);
