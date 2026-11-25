#pragma once
// libSceNet — clean-room native replacement (sockets, resolver, epoll).
//
// Only library start-up is modelled so far. The error codes of this library are not in our
// references, so invalid use fails loudly instead of returning a guessed code.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNet {

/// Starts the network library. A second call while it runs throws (its error code is not in
/// our references).
PS4_API int32_t sceNetInit();
/// Stops it. Throws when it is not running.
PS4_API int32_t sceNetTerm();
/// Whether sceNetInit ran and sceNetTerm did not follow.
PS4_API bool is_initialized();

}  // namespace ps4::libSceNet

PS4_DECLARE_NID_TABLE(libSceNet);
