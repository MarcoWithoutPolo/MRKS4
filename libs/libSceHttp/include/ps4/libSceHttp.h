#pragma once
// libSceHttp — clean-room native replacement (HTTP client).
//
// Only library start-up is modelled. Requests stay stubs: whether a relinked title may reach
// the internet is still to be decided. Error codes of this library are not in our
// references: misuse fails loudly.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceHttp {

/// Starts an HTTP context on a libSceNet pool and a libSceSsl context and returns its id
/// (1, 2, ...). Throws for a pool or SSL context that does not exist and for size 0.
PS4_API int32_t sceHttpInit(int32_t net_pool, int32_t ssl_context, uint64_t pool_size);
/// Ends a context. Throws for an unknown id.
PS4_API int32_t sceHttpTerm(int32_t context);

}  // namespace ps4::libSceHttp

PS4_DECLARE_NID_TABLE(libSceHttp);
