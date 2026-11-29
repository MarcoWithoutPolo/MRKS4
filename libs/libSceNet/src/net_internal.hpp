#pragma once
// libSceNet internals shared by its source files: the libnet error convention and id space.

#include <cstdint>

namespace ps4::libSceNet::detail {

/// Fails a libnet call the way titles expect: the thread's errno (sceNetErrnoLoc) gets the BSD
/// errno, and the call returns SCE_NET_ERROR_<errno> = 0x80410100 | errno (psdevwiki's table:
/// e.g. EBADF 0x80410109, EINTR 0x80410104).
int32_t fail(int32_t err);
/// The next libnet id (epolls now, sockets later share the space): 1, 2, ...
int32_t next_id();

}  // namespace ps4::libSceNet::detail
