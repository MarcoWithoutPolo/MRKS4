// libkernel: event queues (sceKernelCreateEqueue / WaitEqueue) and user events.
//
// An event queue is FreeBSD's kqueue as the PS4 exposes it. User events (EVFILT_USER): a
// thread adds an event with an id, triggers it with a user-data pointer, and a waiter
// receives it. Events added with sceKernelAddUserEvent are level-triggered: once triggered
// they are reported by every wait until they are deleted. Native libraries post their own
// events (equeue_add_event: flips from libSceVideoOut, ...); those are edge-triggered.
// High-resolution timers (EVFILT_HRTIMER) are posted events with a deadline: a wait fires
// every timer that is due, and sleeps until the earliest deadline when nothing is triggered.
// sce functions return 0x80020000 | errno.

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/libkernel.h"

struct KernelEqueue {
    struct UserEvent {
        bool triggered = false;
        void* udata = nullptr;
        uint64_t order = 0;  // trigger order: earlier triggers are reported first
    };

    std::string name;
    std::mutex lock;
    std::condition_variable changed;
    std::map<int32_t, UserEvent> user_events;
    struct PostedEvent {
        bool triggered = false;
        void* udata = nullptr;
        int64_t data = 0;
        uint64_t order = 0;
        std::string unreportable;  // non-empty: reporting it throws this text
        bool armed = false;        // a timer: fires at `deadline`
        std::chrono::steady_clock::time_point deadline;
    };
    std::map<std::pair<int16_t, uint64_t>, PostedEvent> posted_events;  // (filter, ident)
    uint64_t next_order = 0;
    bool deleted = false;
};

namespace ps4::libkernel {
namespace {

int32_t sce(int32_t err) { return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(err)); }

std::mutex g_queues_lock;
std::map<KernelEqueue*, std::shared_ptr<KernelEqueue>> g_queues;

/// The live queue behind a handle, or null for a handle that is not one (EBADF).
std::shared_ptr<KernelEqueue> find_queue(KernelEqueue* eq) {
    const std::lock_guard<std::mutex> guard(g_queues_lock);
    const auto it = g_queues.find(eq);
    return it == g_queues.end() ? nullptr : it->second;
}

}  // namespace

int32_t sceKernelCreateEqueue(KernelEqueue** eq, const char* name) {
    if (eq == nullptr || name == nullptr) throw std::invalid_argument("sceKernelCreateEqueue: null argument");
    auto queue = std::make_shared<KernelEqueue>();
    queue->name = name;
    const std::lock_guard<std::mutex> guard(g_queues_lock);
    g_queues.emplace(queue.get(), queue);
    *eq = queue.get();
    return PS4_OK;
}

int32_t sceKernelDeleteEqueue(KernelEqueue* eq) {
    std::shared_ptr<KernelEqueue> queue;
    {
        const std::lock_guard<std::mutex> guard(g_queues_lock);
        const auto it = g_queues.find(eq);
        if (it == g_queues.end()) return sce(kEBADF);
        queue = it->second;
        g_queues.erase(it);
    }
    const std::lock_guard<std::mutex> guard(queue->lock);
    queue->deleted = true;  // threads still waiting on it return EBADF
    queue->changed.notify_all();
    return PS4_OK;
}

int32_t sceKernelAddUserEvent(KernelEqueue* eq, int32_t id) {
    const auto queue = find_queue(eq);
    if (queue == nullptr) return sce(kEBADF);
    const std::lock_guard<std::mutex> guard(queue->lock);
    queue->user_events.try_emplace(id);  // adding an existing event leaves it as it is (kqueue EV_ADD)
    return PS4_OK;
}

int32_t sceKernelTriggerUserEvent(KernelEqueue* eq, int32_t id, void* udata) {
    const auto queue = find_queue(eq);
    if (queue == nullptr) return sce(kEBADF);
    const std::lock_guard<std::mutex> guard(queue->lock);
    const auto it = queue->user_events.find(id);
    if (it == queue->user_events.end()) return sce(kENOENT);
    if (!it->second.triggered) it->second.order = queue->next_order++;
    it->second.triggered = true;
    it->second.udata = udata;
    queue->changed.notify_all();
    return PS4_OK;
}

int32_t sceKernelDeleteUserEvent(KernelEqueue* eq, int32_t id) {
    const auto queue = find_queue(eq);
    if (queue == nullptr) return sce(kEBADF);
    const std::lock_guard<std::mutex> guard(queue->lock);
    if (queue->user_events.erase(id) == 0) return sce(kENOENT);
    return PS4_OK;
}

int32_t sceKernelWaitEqueue(KernelEqueue* eq, KernelEvent* events, int32_t num, int32_t* out,
                            const uint32_t* timeout_us) {
    const auto queue = find_queue(eq);
    if (queue == nullptr) return sce(kEBADF);
    if (events == nullptr || out == nullptr) throw std::invalid_argument("sceKernelWaitEqueue: null argument");
    if (num < 1) {
        throw std::runtime_error("sceKernelWaitEqueue: waiting for " + std::to_string(num) +
                                 " events is not modelled yet");
    }
    std::unique_lock<std::mutex> guard(queue->lock);
    using clock = std::chrono::steady_clock;
    const auto end = timeout_us == nullptr ? clock::time_point::max()
                                           : clock::now() + std::chrono::microseconds(*timeout_us);
    for (;;) {
        // Fire the timers that are due, and find the next deadline.
        const auto now = clock::now();
        auto next = clock::time_point::max();
        for (auto& [key, e] : queue->posted_events) {
            if (!e.armed) continue;
            if (e.deadline <= now) {
                e.armed = false;
                if (!e.triggered) e.order = queue->next_order++;
                e.triggered = true;
                e.data = 1;  // expirations since the last report (kqueue timers): one-shot, so 1
            } else {
                next = std::min(next, e.deadline);
            }
        }
        const bool ready = queue->deleted ||
                           std::any_of(queue->user_events.begin(), queue->user_events.end(),
                                       [](const auto& e) { return e.second.triggered; }) ||
                           std::any_of(queue->posted_events.begin(), queue->posted_events.end(),
                                       [](const auto& e) { return e.second.triggered; });
        if (ready) break;
        if (now >= end) {
            *out = 0;
            return sce(kETIMEDOUT);
        }
        const auto wake = std::min(next, end);
        thread_may_block();
        if (wake == clock::time_point::max()) {
            queue->changed.wait(guard);
        } else {
            queue->changed.wait_until(guard, wake);
        }
    }
    if (queue->deleted) return sce(kEBADF);

    struct Fired {
        uint64_t order;
        bool user;
        int32_t id;                        // user event
        std::pair<int16_t, uint64_t> key;  // posted event
    };
    std::vector<Fired> fired;
    for (const auto& [id, e] : queue->user_events) {
        if (e.triggered) fired.push_back({e.order, true, id, {}});
    }
    for (const auto& [key, e] : queue->posted_events) {
        if (e.triggered) fired.push_back({e.order, false, 0, key});
    }
    std::sort(fired.begin(), fired.end(), [](const Fired& a, const Fired& b) { return a.order < b.order; });
    const auto n = std::min<std::size_t>(fired.size(), static_cast<std::size_t>(num));
    for (std::size_t i = 0; i < n; ++i) {
        events[i] = KernelEvent{};
        if (fired[i].user) {
            const auto& e = queue->user_events.at(fired[i].id);
            events[i].ident = static_cast<uint64_t>(static_cast<uint32_t>(fired[i].id));
            events[i].filter = kEvfiltUser;
            events[i].udata = e.udata;
            continue;
        }
        auto& e = queue->posted_events.at(fired[i].key);
        if (!e.unreportable.empty()) throw std::runtime_error("sceKernelWaitEqueue: " + e.unreportable);
        events[i].ident = fired[i].key.second;
        events[i].filter = fired[i].key.first;
        events[i].data = e.data;
        events[i].udata = e.udata;
        e.triggered = false;  // edge-triggered (EV_CLEAR)
    }
    *out = static_cast<int32_t>(n);
    return PS4_OK;
}

int32_t equeue_add_event(KernelEqueue* eq, int16_t filter, uint64_t ident, void* udata, const char* unreportable) {
    const auto queue = find_queue(eq);
    if (queue == nullptr) return sce(kEBADF);
    const std::lock_guard<std::mutex> guard(queue->lock);
    auto& e = queue->posted_events[{filter, ident}];
    e.udata = udata;
    e.unreportable = unreportable != nullptr ? unreportable : "";
    return PS4_OK;
}

int32_t sceKernelAddHRTimerEvent(KernelEqueue* eq, int32_t id, const KernelTimespec* time, void* udata) {
    const auto queue = find_queue(eq);
    if (queue == nullptr) return sce(kEBADF);
    if (time == nullptr || time->tv_sec < 0 || time->tv_nsec < 0 || time->tv_nsec >= 1000000000) return sce(kEINVAL);
    const auto delay = std::chrono::seconds(time->tv_sec) + std::chrono::nanoseconds(time->tv_nsec);
    const std::lock_guard<std::mutex> guard(queue->lock);
    auto& e = queue->posted_events[{kEvfiltHrTimer, static_cast<uint64_t>(static_cast<uint32_t>(id))}];
    e.udata = udata;
    e.unreportable.clear();
    e.triggered = false;  // adding it again re-arms it
    e.armed = true;
    e.deadline = std::chrono::steady_clock::now() + delay;
    queue->changed.notify_all();  // a waiter sleeping until a later deadline wakes earlier
    return PS4_OK;
}

int32_t equeue_trigger_event(KernelEqueue* eq, int16_t filter, uint64_t ident, int64_t data) {
    const auto queue = find_queue(eq);
    if (queue == nullptr) return sce(kEBADF);
    const std::lock_guard<std::mutex> guard(queue->lock);
    const auto it = queue->posted_events.find({filter, ident});
    if (it == queue->posted_events.end()) return sce(kENOENT);
    if (!it->second.triggered) it->second.order = queue->next_order++;
    it->second.triggered = true;
    it->second.data = data;
    queue->changed.notify_all();
    return PS4_OK;
}

int32_t equeue_delete_event(KernelEqueue* eq, int16_t filter, uint64_t ident) {
    const auto queue = find_queue(eq);
    if (queue == nullptr) return sce(kEBADF);
    const std::lock_guard<std::mutex> guard(queue->lock);
    if (queue->posted_events.erase({filter, ident}) == 0) return sce(kENOENT);
    return PS4_OK;
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
namespace lk = ps4::libkernel;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelCreateEqueue(KernelEqueue** eq, const char* name) {
    return ps4::guest_call<&lk::sceKernelCreateEqueue>("sceKernelCreateEqueue", eq, name);
}
PS4_REGISTER_NID("D0OdFMjp46I", "sceKernelCreateEqueue", sceKernelCreateEqueue);

PS4_API int32_t PS4_SYSV_ABI sceKernelDeleteEqueue(KernelEqueue* eq) {
    return ps4::guest_call<&lk::sceKernelDeleteEqueue>("sceKernelDeleteEqueue", eq);
}
PS4_REGISTER_NID("jpFjmgAC5AE", "sceKernelDeleteEqueue", sceKernelDeleteEqueue);

PS4_API int32_t PS4_SYSV_ABI sceKernelAddUserEvent(KernelEqueue* eq, int32_t id) {
    return ps4::guest_call<&lk::sceKernelAddUserEvent>("sceKernelAddUserEvent", eq, id);
}
PS4_REGISTER_NID("4R6-OvI2cEA", "sceKernelAddUserEvent", sceKernelAddUserEvent);

PS4_API int32_t PS4_SYSV_ABI sceKernelTriggerUserEvent(KernelEqueue* eq, int32_t id, void* udata) {
    return ps4::guest_call<&lk::sceKernelTriggerUserEvent>("sceKernelTriggerUserEvent", eq, id, udata);
}
PS4_REGISTER_NID("F6e0kwo4cnk", "sceKernelTriggerUserEvent", sceKernelTriggerUserEvent);

PS4_API int32_t PS4_SYSV_ABI sceKernelDeleteUserEvent(KernelEqueue* eq, int32_t id) {
    return ps4::guest_call<&lk::sceKernelDeleteUserEvent>("sceKernelDeleteUserEvent", eq, id);
}
PS4_REGISTER_NID("LJDwdSNTnDg", "sceKernelDeleteUserEvent", sceKernelDeleteUserEvent);

PS4_API int32_t PS4_SYSV_ABI sceKernelWaitEqueue(KernelEqueue* eq, lk::KernelEvent* events, int32_t num,
                                                 int32_t* out, const uint32_t* timeout_us) {
    return ps4::guest_call<&lk::sceKernelWaitEqueue>("sceKernelWaitEqueue", eq, events, num, out, timeout_us);
}
PS4_REGISTER_NID("fzyMKs9kim0", "sceKernelWaitEqueue", sceKernelWaitEqueue);

PS4_API int32_t PS4_SYSV_ABI sceKernelAddHRTimerEvent(KernelEqueue* eq, int32_t id, const lk::KernelTimespec* time,
                                                      void* udata) {
    return ps4::guest_call<&lk::sceKernelAddHRTimerEvent>("sceKernelAddHRTimerEvent", eq, id, time, udata);
}
PS4_REGISTER_NID("R74tt43xP6k", "sceKernelAddHRTimerEvent", sceKernelAddHRTimerEvent);

}  // extern "C"
