#pragma once
// libSceNpTus — clean-room native replacement for NP title user storage (TUS: per-user
// variables and data kept on PSN servers) and title small storage (TSS).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpTus {}  // namespace ps4::libSceNpTus

PS4_DECLARE_NID_TABLE(libSceNpTus);
