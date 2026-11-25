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
/// Creates a memory pool for the network stack and returns its id (1, 2, ...). The host stack
/// needs no guest memory, so the pool only reserves an id. Throws for a NULL name, size 0 or
/// flags (not modelled).
PS4_API int32_t sceNetPoolCreate(const char* name, int32_t size, int32_t flags);
/// Destroys a pool. Throws for an unknown id.
PS4_API int32_t sceNetPoolDestroy(int32_t pool);
/// Whether `pool` is a live pool id (libSceHttp checks the pool it is given).
PS4_API bool pool_exists(int32_t pool);
/// Whether sceNetInit ran and sceNetTerm did not follow.
PS4_API bool is_initialized();

}  // namespace ps4::libSceNet

PS4_DECLARE_NID_TABLE(libSceNet);
