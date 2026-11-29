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

// ---- errno and epoll (src/epoll.cpp) ----
// Errors: a failing call sets the thread's errno (sceNetErrnoLoc) to a BSD errno and returns
// SCE_NET_ERROR_<errno> = 0x80410100 | errno (psdevwiki's table). No reference documents the
// epoll calls: signatures, the event layout and the operation numbers are derived from
// Bloodborne's calls (ADD is named by the title's "sceNetEpollControl(ADD)" string; MOD / DEL
// inferred), and the timeout unit is inferred (the title passes milliseconds * 1000).
inline constexpr int32_t kEINTR = 4, kEBADF = 9, kEFAULT = 14, kEINVAL = 22;
inline constexpr int32_t kEpollCtlAdd = 1, kEpollCtlMod = 2, kEpollCtlDel = 3;
inline constexpr uint32_t kEpollIn = 1, kEpollOut = 2;

/// SceNetEpollEvent (24 bytes).
struct EpollEvent {
    uint32_t events;  ///< kEpoll* bits
    uint32_t reserved;
    uint64_t ident;   ///< (inferred; titles zero it)
    uint64_t data;    ///< the title's own value, handed back by sceNetEpollWait
};
static_assert(sizeof(EpollEvent) == 24);

/// The calling thread's libnet errno.
PS4_API int32_t* sceNetErrnoLoc();
/// Creates an epoll object and returns its libnet id (> 0). Flags other than 0 throw.
PS4_API int32_t sceNetEpollCreate(const char* name, int32_t flags);
/// Registers / changes / removes socket `id`. The offline stack has no sockets yet, so every
/// id is EBADF; EBADF for an unknown epoll, EINVAL for another op, EFAULT for a NULL event
/// with ADD / MOD.
PS4_API int32_t sceNetEpollControl(int32_t eid, int32_t op, int32_t id, const EpollEvent* event);
/// Waits up to `timeout_us` (0: poll, negative: until aborted) and returns the number of
/// ready events: always 0, since nothing can become ready offline. EINTR when
/// sceNetEpollAbort wakes it, EBADF when the epoll is destroyed meanwhile (or unknown),
/// EINVAL for max_events <= 0, EFAULT for NULL events.
PS4_API int32_t sceNetEpollWait(int32_t eid, EpollEvent* events, int32_t max_events, int32_t timeout_us);
/// Wakes the threads waiting on the epoll (their waits fail with EINTR). `flags` is recorded
/// only (Bloodborne passes 1; its meaning is not known). EBADF.
PS4_API int32_t sceNetEpollAbort(int32_t eid, int32_t flags);
/// Destroys an epoll; threads still waiting return EBADF. EBADF for an unknown id.
PS4_API int32_t sceNetEpollDestroy(int32_t eid);

}  // namespace ps4::libSceNet

PS4_DECLARE_NID_TABLE(libSceNet);
