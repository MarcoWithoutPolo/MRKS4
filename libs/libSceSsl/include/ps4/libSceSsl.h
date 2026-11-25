#pragma once
// libSceSsl — clean-room native replacement (TLS for libSceHttp).
//
// Only library start-up is modelled. Error codes of this library are not in our references:
// misuse fails loudly instead of returning a guessed code.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceSsl {

/// Starts an SSL context with a `pool_size`-byte memory pool and returns its id (1, 2, ...).
/// The host TLS stack needs no guest memory. Throws for size 0.
PS4_API int32_t sceSslInit(uint64_t pool_size);
/// Ends a context. Throws for an unknown id.
PS4_API int32_t sceSslTerm(int32_t context);
/// Whether `context` is a live SSL context (libSceHttp checks the id it is given).
PS4_API bool is_context(int32_t context);

}  // namespace ps4::libSceSsl

PS4_DECLARE_NID_TABLE(libSceSsl);
