// libSceNet: epoll objects (sceNetEpoll*) and the libnet errno (sceNetErrnoLoc).
//
// The network a title sees is not connected (libSceNetCtl), so no socket can ever become
// ready: a wait sleeps out its timeout and reports no events, which every caller in Bloodborne
// handles (Havok and Fsnio poll with timeout 0; ExtNetwork2 and HavokScript wait milliseconds).
// Layouts and operation numbers are derived from Bloodborne's calls (see the header).

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "net_internal.hpp"
#include "ps4/libSceNet.h"

namespace ps4::libSceNet {
namespace {

struct Epoll {
    std::string name;
    std::map<int32_t, EpollEvent> registered;  // socket id -> event (none can exist yet)
    uint64_t aborts = 0;  // bumped by sceNetEpollAbort: waits that started before it end with EINTR
    bool destroyed = false;
    std::condition_variable changed;
};

std::mutex g_lock;
std::map<int32_t, std::shared_ptr<Epoll>> g_epolls;
std::atomic<int32_t> g_next_id{1};
thread_local int32_t t_errno = 0;

std::shared_ptr<Epoll> find(int32_t eid) {
    const auto it = g_epolls.find(eid);
    return it == g_epolls.end() ? nullptr : it->second;
}

}  // namespace

namespace detail {
int32_t fail(int32_t err) {
    t_errno = err;
    return static_cast<int32_t>(0x80410100u | static_cast<uint32_t>(err));
}
int32_t next_id() { return g_next_id.fetch_add(1); }
}  // namespace detail

int32_t* sceNetErrnoLoc() { return &t_errno; }

int32_t sceNetEpollCreate(const char* name, int32_t flags) {
    if (flags != 0) throw std::runtime_error("sceNetEpollCreate: flags " + std::to_string(flags) + " are not modelled yet");
    auto ep = std::make_shared<Epoll>();
    if (name != nullptr) ep->name = name;
    const std::lock_guard<std::mutex> guard(g_lock);
    const int32_t id = detail::next_id();
    g_epolls.emplace(id, std::move(ep));
    return id;
}

int32_t sceNetEpollControl(int32_t eid, int32_t op, int32_t id, const EpollEvent* event) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto ep = find(eid);
    if (ep == nullptr) return detail::fail(kEBADF);
    if (op != kEpollCtlAdd && op != kEpollCtlMod && op != kEpollCtlDel) return detail::fail(kEINVAL);
    if ((op == kEpollCtlAdd || op == kEpollCtlMod) && event == nullptr) return detail::fail(kEFAULT);
    // Only sockets can be registered. Offline none ever becomes ready, so a registration is
    // only remembered (MOD / DEL of one that is not registered: ENOENT, as BSD).
    if (!detail::socket_exists(id)) return detail::fail(kEBADF);
    const auto reg = ep->registered.find(id);
    switch (op) {
        case kEpollCtlAdd:
            if (reg != ep->registered.end()) return detail::fail(kEEXIST);
            ep->registered.emplace(id, *event);
            break;
        case kEpollCtlMod:
            if (reg == ep->registered.end()) return detail::fail(kENOENT);
            reg->second = *event;
            break;
        default:
            if (reg == ep->registered.end()) return detail::fail(kENOENT);
            ep->registered.erase(reg);
            break;
    }
    return PS4_OK;
}

int32_t sceNetEpollWait(int32_t eid, EpollEvent* events, int32_t max_events, int32_t timeout_us) {
    std::unique_lock<std::mutex> guard(g_lock);
    const auto ep = find(eid);
    if (ep == nullptr) return detail::fail(kEBADF);
    if (max_events <= 0) return detail::fail(kEINVAL);
    if (events == nullptr) return detail::fail(kEFAULT);
    const uint64_t aborts = ep->aborts;
    const auto woken = [&] { return ep->destroyed || ep->aborts != aborts; };
    if (timeout_us < 0) {
        ep->changed.wait(guard, woken);
    } else if (timeout_us > 0) {
        ep->changed.wait_for(guard, std::chrono::microseconds(timeout_us), woken);
    }
    if (ep->destroyed) return detail::fail(kEBADF);
    if (ep->aborts != aborts) return detail::fail(kEINTR);
    return 0;  // nothing is ready: the network is not connected
}

int32_t sceNetEpollAbort(int32_t eid, int32_t flags) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto ep = find(eid);
    if (ep == nullptr) return detail::fail(kEBADF);
    (void)flags;  // Bloodborne passes 1; its meaning is not known, and waking the waiters is all an abort can do here
    ++ep->aborts;
    ep->changed.notify_all();
    return PS4_OK;
}

int32_t sceNetEpollDestroy(int32_t eid) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto ep = find(eid);
    if (ep == nullptr) return detail::fail(kEBADF);
    ep->destroyed = true;  // a thread still waiting returns EBADF
    ep->changed.notify_all();
    g_epolls.erase(eid);
    return PS4_OK;
}

}  // namespace ps4::libSceNet

// ---- Guest entry points -------------------------------------------------------
namespace n = ps4::libSceNet;

extern "C" {

PS4_API int32_t* PS4_SYSV_ABI sceNetErrnoLoc(void) {
    return ps4::guest_call<&n::sceNetErrnoLoc>("sceNetErrnoLoc");
}
PS4_REGISTER_NID("HQOwnfMGipQ", "sceNetErrnoLoc", sceNetErrnoLoc);

PS4_API int32_t PS4_SYSV_ABI sceNetEpollCreate(const char* name, int32_t flags) {
    return ps4::guest_call<&n::sceNetEpollCreate>("sceNetEpollCreate", name, flags);
}
PS4_REGISTER_NID("SF47kB2MNTo", "sceNetEpollCreate", sceNetEpollCreate);

PS4_API int32_t PS4_SYSV_ABI sceNetEpollControl(int32_t eid, int32_t op, int32_t id, const n::EpollEvent* event) {
    return ps4::guest_call<&n::sceNetEpollControl>("sceNetEpollControl", eid, op, id, event);
}
PS4_REGISTER_NID("ZVw46bsasAk", "sceNetEpollControl", sceNetEpollControl);

PS4_API int32_t PS4_SYSV_ABI sceNetEpollWait(int32_t eid, n::EpollEvent* events, int32_t max_events, int32_t timeout_us) {
    return ps4::guest_call<&n::sceNetEpollWait>("sceNetEpollWait", eid, events, max_events, timeout_us);
}
PS4_REGISTER_NID("drjIbDbA7UQ", "sceNetEpollWait", sceNetEpollWait);

PS4_API int32_t PS4_SYSV_ABI sceNetEpollAbort(int32_t eid, int32_t flags) {
    return ps4::guest_call<&n::sceNetEpollAbort>("sceNetEpollAbort", eid, flags);
}
PS4_REGISTER_NID("w21YgGGNtBk", "sceNetEpollAbort", sceNetEpollAbort);

PS4_API int32_t PS4_SYSV_ABI sceNetEpollDestroy(int32_t eid) {
    return ps4::guest_call<&n::sceNetEpollDestroy>("sceNetEpollDestroy", eid);
}
PS4_REGISTER_NID("Inp1lfL+Jdw", "sceNetEpollDestroy", sceNetEpollDestroy);

}  // extern "C"
