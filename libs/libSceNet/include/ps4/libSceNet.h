#pragma once
// libSceNet — clean-room native replacement (sockets, resolver, epoll).
//
// The network is not connected (docs/np_offline.md): sockets and resolvers are local objects,
// nothing is reachable, numeric host names resolve without DNS. Error codes follow psdevwiki's
// table (SCE_NET_ERROR_<errno> = 0x80410100 | errno); what no reference covers fails loudly.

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
inline constexpr int32_t kENOENT = 2, kEEXIST = 17, kENOSPC = 28, kEAGAIN = 35, kEPROTOTYPE = 41,
                         kEAFNOSUPPORT = 47, kENETUNREACH = 51, kENOTCONN = 57, kECONNREFUSED = 61;
/// The resolver's own errno: SCE_NET_ERROR_RESOLVER_ENODNS = 0x804101E1 (psdevwiki).
inline constexpr int32_t kResolverENodns = 225;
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
/// Registers / changes / removes socket `id` (no socket ever becomes ready offline). EBADF for
/// an unknown epoll or socket, EINVAL for another op, EFAULT for a NULL event with ADD / MOD,
/// EEXIST for a second ADD, ENOENT for MOD / DEL of a socket not registered.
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

// ---- Sockets, byte order, address text, resolver (src/sockets.cpp) ----
inline constexpr int32_t kAfInet = 2, kAfInet6 = 28;  // FreeBSD
inline constexpr int32_t kSockStream = 1, kSockDgram = 2, kSockRaw = 3, kSockDgramP2p = 6;  // OpenOrbis
inline constexpr int32_t kMsgDontwait = 0x80;  // FreeBSD MSG_DONTWAIT

/// SceNetSockaddrIn (16 bytes, BSD layout): port and address in network byte order.
struct SockaddrIn {
    uint8_t sin_len;
    uint8_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t sin_zero[8];
};
static_assert(sizeof(SockaddrIn) == 16);

PS4_API uint16_t sceNetHtons(uint16_t v);
PS4_API uint16_t sceNetNtohs(uint16_t v);
PS4_API uint32_t sceNetHtonl(uint32_t v);
PS4_API uint32_t sceNetNtohl(uint32_t v);
/// Dotted-quad text to a network-order address: 1, or 0 for text that is not one. Another
/// family: EAFNOSUPPORT; NULL: EFAULT. IPv6 throws (not modelled).
PS4_API int32_t sceNetInetPton(int32_t af, const char* src, void* dst);
/// Address to dotted-quad text in dst: dst, or NULL with errno ENOSPC (too small),
/// EAFNOSUPPORT, EFAULT. IPv6 throws (not modelled).
PS4_API const char* sceNetInetNtop(int32_t af, const void* src, char* dst, uint32_t size);
/// Creates a socket (AF_INET / AF_INET6; STREAM, DGRAM, RAW, DGRAM_P2P) and returns its id.
/// Another family: EAFNOSUPPORT; another type: EPROTOTYPE.
PS4_API int32_t sceNetSocket(const char* name, int32_t family, int32_t type, int32_t protocol);
/// Closes a socket. EBADF for an unknown id.
PS4_API int32_t sceNetSocketClose(int32_t id);
/// Connects: another host ENETUNREACH (no route offline); 127/8: ECONNREFUSED for a stream
/// socket (nothing listens), recorded as the default peer for a datagram socket. EBADF,
/// EFAULT (NULL), EINVAL (addrlen < 16), EAFNOSUPPORT; IPv6 throws.
PS4_API int32_t sceNetConnect(int32_t id, const SockaddrIn* addr, uint32_t addrlen);
/// Receives: a stream socket is never connected (ENOTCONN); a datagram socket has nothing to
/// receive: EAGAIN with kMsgDontwait, and a blocking wait (which would never end) throws.
PS4_API int32_t sceNetRecv(int32_t id, void* buf, uint64_t len, int32_t flags);
/// Creates a resolver and returns its id; `pool` is recorded. Flags other than 0 throw.
PS4_API int32_t sceNetResolverCreate(const char* name, int32_t pool, int32_t flags);
/// Destroys a resolver. EBADF for an unknown id.
PS4_API int32_t sceNetResolverDestroy(int32_t rid);
/// Name to IPv4 address (network order): a dotted-quad name is converted at once; any other
/// name fails with SCE_NET_ERROR_RESOLVER_ENODNS (no DNS server offline). EBADF for an unknown
/// resolver, EINVAL for NULL. Timeout, retry and flags change nothing here.
PS4_API int32_t sceNetResolverStartNtoa(int32_t rid, const char* hostname, uint32_t* addr_be, int32_t timeout,
                                        int32_t retry, int32_t flags);

}  // namespace ps4::libSceNet

PS4_DECLARE_NID_TABLE(libSceNet);
