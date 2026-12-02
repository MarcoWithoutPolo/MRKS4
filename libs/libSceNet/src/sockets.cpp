// libSceNet: sockets, byte order, address text and the DNS resolver, on a console whose
// network is not connected (libSceNetCtl reports "disconnected"; docs/np_offline.md).
//
// Sockets are local objects and can be created, connected (UDP to the loopback net) and
// closed, but nothing is reachable: a TCP connect to another host fails with ENETUNREACH (no
// route), to 127/8 with ECONNREFUSED (nothing ever listens), and no data ever arrives. The
// resolver turns numeric dotted-quad names into addresses (no DNS needed); any other name
// fails with SCE_NET_ERROR_RESOLVER_ENODNS, as a console without a DNS server answers.
//
// Numbers (FreeBSD, as the PS4 network stack is): AF_INET 2, AF_INET6 28; socket types from
// the OpenOrbis headers (STREAM 1, DGRAM 2, RAW 3, DGRAM_P2P 6); MSG_DONTWAIT 0x80; errno
// values EAGAIN 35, EPROTOTYPE 41, EAFNOSUPPORT 47, ENETUNREACH 51, ENOTCONN 57,
// ECONNREFUSED 61, ENOSPC 28, and the resolver's ENODNS 225. The SCE_NET_ERROR_* codes they
// make (0x80410100 | errno) are in psdevwiki's error table (EAGAIN 0x80410123, EPROTOTYPE
// 0x80410129, EAFNOSUPPORT 0x8041012f, ENETUNREACH 0x80410133, ENOTCONN 0x80410139,
// ECONNREFUSED 0x8041013d, RESOLVER_ENODNS 0x804101e1).

#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

#include "net_internal.hpp"
#include "ps4/libSceNet.h"

namespace ps4::libSceNet {
namespace {

struct Socket {
    std::string name;
    int32_t family = 0;
    int32_t type = 0;
    int32_t protocol = 0;
    bool connected = false;  // a UDP socket with a default peer on the loopback net
};

struct Resolver {
    std::string name;
    int32_t pool = 0;
};

std::mutex g_lock;
std::map<int32_t, Socket> g_sockets;
std::map<int32_t, Resolver> g_resolvers;

bool loopback(uint32_t addr_be) { return (addr_be & 0xFFu) == 127u; }  // first octet in memory order

/// Parses "a.b.c.d" (each 0..255, decimal, no extra characters) into network byte order.
bool parse_ipv4(const char* s, uint32_t* out_be) {
    uint32_t parts[4];
    int n = 0;
    const char* p = s;
    while (n < 4) {
        if (*p < '0' || *p > '9') return false;
        uint32_t v = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + static_cast<uint32_t>(*p - '0');
            if (++digits > 3 || v > 255) return false;
            ++p;
        }
        parts[n++] = v;
        if (n < 4) {
            if (*p != '.') return false;
            ++p;
        }
    }
    if (*p != '\0') return false;
    *out_be = parts[0] | (parts[1] << 8) | (parts[2] << 16) | (parts[3] << 24);
    return true;
}

}  // namespace

namespace detail {
bool socket_exists(int32_t id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return g_sockets.count(id) != 0;
}
}  // namespace detail

uint16_t sceNetHtons(uint16_t v) { return static_cast<uint16_t>((v >> 8) | (v << 8)); }
uint16_t sceNetNtohs(uint16_t v) { return sceNetHtons(v); }
uint32_t sceNetHtonl(uint32_t v) { return __builtin_bswap32(v); }
uint32_t sceNetNtohl(uint32_t v) { return __builtin_bswap32(v); }

int32_t sceNetInetPton(int32_t af, const char* src, void* dst) {
    if (af == kAfInet6) throw std::runtime_error("sceNetInetPton: IPv6 addresses are not modelled yet");
    if (af != kAfInet) return detail::fail(kEAFNOSUPPORT);
    if (src == nullptr || dst == nullptr) return detail::fail(kEFAULT);
    uint32_t a = 0;
    if (!parse_ipv4(src, &a)) return 0;
    std::memcpy(dst, &a, 4);
    return 1;
}

const char* sceNetInetNtop(int32_t af, const void* src, char* dst, uint32_t size) {
    if (af == kAfInet6) throw std::runtime_error("sceNetInetNtop: IPv6 addresses are not modelled yet");
    if (af != kAfInet) {
        detail::fail(kEAFNOSUPPORT);
        return nullptr;
    }
    if (src == nullptr || dst == nullptr) {
        detail::fail(kEFAULT);
        return nullptr;
    }
    const auto* b = static_cast<const uint8_t*>(src);
    char text[16];
    const int n = std::snprintf(text, sizeof text, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    if (n < 0 || static_cast<uint32_t>(n) + 1 > size) {
        detail::fail(kENOSPC);
        return nullptr;
    }
    std::memcpy(dst, text, static_cast<std::size_t>(n) + 1);
    return dst;
}

int32_t sceNetSocket(const char* name, int32_t family, int32_t type, int32_t protocol) {
    if (family != kAfInet && family != kAfInet6) return detail::fail(kEAFNOSUPPORT);
    if (type != kSockStream && type != kSockDgram && type != kSockRaw && type != kSockDgramP2p) {
        return detail::fail(kEPROTOTYPE);
    }
    Socket s;
    if (name != nullptr) s.name = name;
    s.family = family;
    s.type = type;
    s.protocol = protocol;
    const std::lock_guard<std::mutex> guard(g_lock);
    const int32_t id = detail::next_id();
    g_sockets.emplace(id, std::move(s));
    return id;
}

int32_t sceNetSocketClose(int32_t id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_sockets.erase(id) == 0) return detail::fail(kEBADF);
    return PS4_OK;
}

int32_t sceNetConnect(int32_t id, const SockaddrIn* addr, uint32_t addrlen) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_sockets.find(id);
    if (it == g_sockets.end()) return detail::fail(kEBADF);
    if (addr == nullptr) return detail::fail(kEFAULT);
    if (addrlen < sizeof(SockaddrIn)) return detail::fail(kEINVAL);
    if (addr->sin_family != kAfInet || it->second.family != kAfInet) {
        if (addr->sin_family == kAfInet6) throw std::runtime_error("sceNetConnect: IPv6 is not modelled yet");
        return detail::fail(kEAFNOSUPPORT);
    }
    if (!loopback(addr->sin_addr)) return detail::fail(kENETUNREACH);  // no route: not connected
    if (it->second.type == kSockStream) return detail::fail(kECONNREFUSED);  // nothing listens
    it->second.connected = true;  // a datagram socket only records its default peer
    return PS4_OK;
}

int32_t sceNetRecv(int32_t id, void* buf, uint64_t len, int32_t flags) {
    Socket s;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        const auto it = g_sockets.find(id);
        if (it == g_sockets.end()) return detail::fail(kEBADF);
        s = it->second;
    }
    if (buf == nullptr && len != 0) return detail::fail(kEFAULT);
    if (s.type == kSockStream) return detail::fail(kENOTCONN);  // no TCP connection can exist offline
    if ((flags & kMsgDontwait) != 0) return detail::fail(kEAGAIN);
    // A blocking receive on a datagram socket waits for a packet that cannot arrive. Waking it
    // needs sceNetSocketAbort / close semantics that are not modelled yet.
    throw std::runtime_error("sceNetRecv: blocking receive on datagram socket " + std::to_string(id) + " (" + s.name +
                             ") would wait forever offline; socket abort is not modelled yet");
}

int32_t sceNetResolverCreate(const char* name, int32_t pool, int32_t flags) {
    if (flags != 0) throw std::runtime_error("sceNetResolverCreate: flags " + std::to_string(flags) + " are not modelled yet");
    Resolver r;
    if (name != nullptr) r.name = name;
    r.pool = pool;
    const std::lock_guard<std::mutex> guard(g_lock);
    const int32_t id = detail::next_id();
    g_resolvers.emplace(id, std::move(r));
    return id;
}

int32_t sceNetResolverDestroy(int32_t rid) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_resolvers.erase(rid) == 0) return detail::fail(kEBADF);
    return PS4_OK;
}

int32_t sceNetResolverStartNtoa(int32_t rid, const char* hostname, uint32_t* addr_be, int32_t timeout, int32_t retry,
                                int32_t flags) {
    (void)timeout;  // the answer is immediate either way
    (void)retry;
    (void)flags;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        if (g_resolvers.count(rid) == 0) return detail::fail(kEBADF);
    }
    if (hostname == nullptr || addr_be == nullptr) return detail::fail(kEINVAL);
    uint32_t a = 0;
    if (parse_ipv4(hostname, &a)) {
        *addr_be = a;
        return PS4_OK;
    }
    return detail::fail(kResolverENodns);  // no DNS server without a network connection
}

}  // namespace ps4::libSceNet

// ---- Guest entry points -------------------------------------------------------
namespace n = ps4::libSceNet;

extern "C" {

PS4_API uint16_t PS4_SYSV_ABI sceNetHtons(uint16_t v) { return ps4::guest_call<&n::sceNetHtons>("sceNetHtons", v); }
PS4_REGISTER_NID("iWQWrwiSt8A", "sceNetHtons", sceNetHtons);
PS4_API uint16_t PS4_SYSV_ABI sceNetNtohs(uint16_t v) { return ps4::guest_call<&n::sceNetNtohs>("sceNetNtohs", v); }
PS4_REGISTER_NID("Rbvt+5Y2iEw", "sceNetNtohs", sceNetNtohs);
PS4_API uint32_t PS4_SYSV_ABI sceNetHtonl(uint32_t v) { return ps4::guest_call<&n::sceNetHtonl>("sceNetHtonl", v); }
PS4_REGISTER_NID("9T2pDF2Ryqg", "sceNetHtonl", sceNetHtonl);
PS4_API uint32_t PS4_SYSV_ABI sceNetNtohl(uint32_t v) { return ps4::guest_call<&n::sceNetNtohl>("sceNetNtohl", v); }
PS4_REGISTER_NID("pQGpHYopAIY", "sceNetNtohl", sceNetNtohl);

PS4_API int32_t PS4_SYSV_ABI sceNetInetPton(int32_t af, const char* src, void* dst) {
    return ps4::guest_call<&n::sceNetInetPton>("sceNetInetPton", af, src, dst);
}
PS4_REGISTER_NID("8Kcp5d-q1Uo", "sceNetInetPton", sceNetInetPton);

PS4_API const char* PS4_SYSV_ABI sceNetInetNtop(int32_t af, const void* src, char* dst, uint32_t size) {
    return ps4::guest_call<&n::sceNetInetNtop>("sceNetInetNtop", af, src, dst, size);
}
PS4_REGISTER_NID("9vA2aW+CHuA", "sceNetInetNtop", sceNetInetNtop);

PS4_API int32_t PS4_SYSV_ABI sceNetSocket(const char* name, int32_t family, int32_t type, int32_t protocol) {
    return ps4::guest_call<&n::sceNetSocket>("sceNetSocket", name, family, type, protocol);
}
PS4_REGISTER_NID("Q4qBuN-c0ZM", "sceNetSocket", sceNetSocket);

PS4_API int32_t PS4_SYSV_ABI sceNetSocketClose(int32_t id) {
    return ps4::guest_call<&n::sceNetSocketClose>("sceNetSocketClose", id);
}
PS4_REGISTER_NID("45ggEzakPJQ", "sceNetSocketClose", sceNetSocketClose);

PS4_API int32_t PS4_SYSV_ABI sceNetConnect(int32_t id, const n::SockaddrIn* addr, uint32_t addrlen) {
    return ps4::guest_call<&n::sceNetConnect>("sceNetConnect", id, addr, addrlen);
}
PS4_REGISTER_NID("OXXX4mUk3uk", "sceNetConnect", sceNetConnect);

PS4_API int32_t PS4_SYSV_ABI sceNetRecv(int32_t id, void* buf, uint64_t len, int32_t flags) {
    return ps4::guest_call<&n::sceNetRecv>("sceNetRecv", id, buf, len, flags);
}
PS4_REGISTER_NID("9wO9XrMsNhc", "sceNetRecv", sceNetRecv);

PS4_API int32_t PS4_SYSV_ABI sceNetResolverCreate(const char* name, int32_t pool, int32_t flags) {
    return ps4::guest_call<&n::sceNetResolverCreate>("sceNetResolverCreate", name, pool, flags);
}
PS4_REGISTER_NID("C4UgDHHPvdw", "sceNetResolverCreate", sceNetResolverCreate);

PS4_API int32_t PS4_SYSV_ABI sceNetResolverDestroy(int32_t rid) {
    return ps4::guest_call<&n::sceNetResolverDestroy>("sceNetResolverDestroy", rid);
}
PS4_REGISTER_NID("kJlYH5uMAWI", "sceNetResolverDestroy", sceNetResolverDestroy);

PS4_API int32_t PS4_SYSV_ABI sceNetResolverStartNtoa(int32_t rid, const char* hostname, uint32_t* addr_be,
                                                     int32_t timeout, int32_t retry, int32_t flags) {
    return ps4::guest_call<&n::sceNetResolverStartNtoa>("sceNetResolverStartNtoa", rid, hostname, addr_be, timeout,
                                                        retry, flags);
}
PS4_REGISTER_NID("Nd91WaWmG2w", "sceNetResolverStartNtoa", sceNetResolverStartNtoa);

}  // extern "C"
