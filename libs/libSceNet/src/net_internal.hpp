#pragma once
// libSceNet internals shared by its source files: the libnet error convention and id space.

#include <cstdint>

namespace ps4::libSceNet::detail {

/// Fails a libnet call the way titles expect: the thread's errno (sceNetErrnoLoc) gets the BSD
/// errno, and the call returns SCE_NET_ERROR_<errno> = 0x80410100 | errno (psdevwiki's table:
/// e.g. EBADF 0x80410109, EINTR 0x80410104).
int32_t fail(int32_t err);
/// The next libnet id (epolls, sockets and resolvers share the space): 1, 2, ... Thread-safe.
int32_t next_id();
/// Whether `id` is a live socket (sockets.cpp).
bool socket_exists(int32_t id);

}  // namespace ps4::libSceNet::detail
