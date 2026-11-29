#pragma once
// libSceNpAuth — clean-room native replacement for NP authorisation (PSN authorization codes and ID tokens for game servers).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpAuth {}  // namespace ps4::libSceNpAuth

PS4_DECLARE_NID_TABLE(libSceNpAuth);
