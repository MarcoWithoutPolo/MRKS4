// Watching guest memory for CPU writes, and GPU-owned memory (see ps4/guest_watch.h). Our own design.

#include "ps4/guest_watch.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace ps4::libkernel {
bool guest_single_view(uint64_t at, uint64_t len);  // memory.cpp
}

namespace ps4::libkernel::guest_watch {
namespace {

// A unit caught writing this many times is given up on (hot).
constexpr uint32_t kHotFaults = 8;

struct Unit {
    uint64_t written = 0;  // generation of the last write (or fetch) recorded
    uint32_t faults = 0;
    bool watched = false;  // read-only, a write faults
    bool owned = false;    // no access: the owner holds the current bytes
    bool readable = false;  // owned, but read-only rather than no access (Fetched::BytesSoFar)
    bool busy = false;     // the owner is fetching it
    bool hot = false;
};

struct State {
    std::mutex lock;
    std::unordered_map<uint64_t, Unit> units;  // by unit index (address / kUnit)
    uint64_t generation = 1;
    std::atomic<uint64_t> published{1};  // `generation`, readable without the lock
    Stats stats;
    Fetch owner = nullptr;
    bool handler = false;
    std::vector<std::pair<uint64_t, uint64_t>> os_writes;  // unit ranges [first, last] between begin_write and end_write
};

// Whether the OS is writing unit `k` (begin_write): it must stay writable.
bool os_writing(const State& s, uint64_t k) {
    for (const auto& [first, last] : s.os_writes) {
        if (k >= first && k <= last) return true;
    }
    return false;
}

State& state() {
    static State* s = new State;  // lives for the whole process (the fault handler uses it)
    return *s;
}

void bump(State& s, Unit& u) {
    u.written = ++s.generation;
    s.published.store(s.generation, std::memory_order_release);
}

#if defined(_WIN32)
// Whether [at, at + len) is one region of committed memory with protection `prot`.
bool region_is(uint64_t at, uint64_t len, DWORD prot) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof mbi) == 0) return false;
    const uint64_t region_end = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
    return mbi.State == MEM_COMMIT && mbi.Protect == prot && region_end >= at + len;
}

bool protect(uint64_t unit, DWORD prot) {
    DWORD old = 0;
    return VirtualProtect(reinterpret_cast<void*>(unit * kUnit), kUnit, prot, &old) != 0;
}

// An owned unit back in guest memory: the owner's bytes are fetched without the lock (it may
// wait for the GPU), then put in place and the unit left writable and unwatched. Called with
// `guard` held; returns with it held. Another thread already fetching it: false (retry later).
bool release_owned(State& s, std::unique_lock<std::mutex>& guard, uint64_t k) {
    Unit& u = s.units[k];
    if (u.busy) return false;
    u.busy = true;
    // A readable unit faults only on writes: handed back readable again, the write would fault
    // forever - it is given back writable whatever the owner says (thread that cannot wait).
    const bool was_readable = u.readable;
    const Fetch owner = s.owner;
    guard.unlock();
    thread_local std::vector<uint8_t> bytes(kUnit);
    const Fetched got = owner != nullptr ? owner(k * kUnit, (k + 1) * kUnit, bytes.data()) : Fetched::Nothing;
    guard.lock();
    Unit& v = s.units[k];  // (the map may have grown meanwhile)
    if (!v.busy) return true;  // forgotten meanwhile (unmapped or re-protected): leave it
    protect(k, PAGE_READWRITE);
    if (got != Fetched::Nothing) std::memcpy(reinterpret_cast<void*>(k * kUnit), bytes.data(), kUnit);
    v.busy = false;
    bump(s, v);
    if (got == Fetched::BytesSoFar && !was_readable) {
        // Readable, still owned: a write faults and fetches again (then waiting for the owner).
        protect(k, PAGE_READONLY);
        v.readable = true;
        ++s.stats.read_only;
        return true;
    }
    if (v.owned) --s.stats.owned;
    v.owned = false;
    v.readable = false;
    ++s.stats.fetched;
    // (A unit the CPU keeps taking back is hot too: owning it again would make every CPU
    // access wait for the GPU.)
    if (++v.faults >= kHotFaults && !v.hot) {
        v.hot = true;
        ++s.stats.hot;
    }
    return true;
}

// A write to a watched unit: recorded, the unit made writable, the write retried. Any access
// to an owned unit: its bytes fetched from the owner first.
LONG CALLBACK on_fault(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
    const bool write = r->ExceptionInformation[0] == 1;
    const uint64_t address = static_cast<uint64_t>(r->ExceptionInformation[1]);
    State& s = state();
    std::unique_lock<std::mutex> guard(s.lock);
    const auto it = s.units.find(address / kUnit);
    if (it == s.units.end()) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t k = it->first;
    if (it->second.owned) {
        // (A read of a readable one: it became readable between the fault and the lock.)
        if (!write && it->second.readable && !it->second.busy) return EXCEPTION_CONTINUE_EXECUTION;
        if (!release_owned(s, guard, k)) {
            guard.unlock();
            SwitchToThread();  // another thread is fetching it: retry the access
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    Unit& u = it->second;
    if (!write) {
        // Only owned units fault on reads: this one was released between the fault and the lock.
        return region_is(k * kUnit, kUnit, PAGE_READWRITE) || region_is(k * kUnit, kUnit, PAGE_READONLY) ? EXCEPTION_CONTINUE_EXECUTION
                                                                                                          : EXCEPTION_CONTINUE_SEARCH;
    }
    if (!u.watched) {
        // Another thread's write made it writable between this fault and the lock.
        return region_is(k * kUnit, kUnit, PAGE_READWRITE) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
    }
    if (!protect(k, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
    u.watched = false;
    bump(s, u);
    if (++u.faults >= kHotFaults) {
        u.hot = true;
        ++s.stats.hot;
    }
    ++s.stats.faults;
    --s.stats.watched;
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Common checks of watch() and own(): the units of [begin, end) may be protected.
bool may_protect(State& s, uint64_t first, uint64_t last) {
    if (!guest_single_view(first * kUnit, (last + 1 - first) * kUnit)) {
        const std::lock_guard<std::mutex> guard(s.lock);
        ++s.stats.refused_view;
        return false;
    }
    const std::lock_guard<std::mutex> guard(s.lock);
    if (!s.handler) {
        // First in line: other handlers (libkernel's traps) never see these faults.
        if (AddVectoredExceptionHandler(1, on_fault) == nullptr) return false;
        s.handler = true;
    }
    for (uint64_t k = first; k <= last; ++k) {
        const auto it = s.units.find(k);
        if (it != s.units.end() && (it->second.hot || it->second.busy)) {
            ++s.stats.refused_hot;
            return false;
        }
        if (os_writing(s, k)) {
            ++s.stats.refused_writing;
            return false;
        }
    }
    return true;
}
#endif

}  // namespace

bool watch(uint64_t begin, uint64_t end, uint64_t* generation) {
    State& s = state();
#if defined(_WIN32)
    if (end <= begin || generation == nullptr) return false;
    const uint64_t first = begin / kUnit, last = (end - 1) / kUnit;
    // Whole units are protected: all of them must be guest memory seen only here.
    if (!may_protect(s, first, last)) {
        const std::lock_guard<std::mutex> guard(s.lock);
        ++s.stats.refused;
        return false;
    }
    const std::lock_guard<std::mutex> guard(s.lock);
    for (uint64_t k = first; k <= last; ++k) {
        Unit& u = s.units[k];
        if (u.watched || u.owned) continue;  // (an owned unit faults on writes as well)
        // (An OS write may have begun since may_protect looked.)
        if (os_writing(s, k) || !region_is(k * kUnit, kUnit, PAGE_READWRITE) || !protect(k, PAGE_READONLY)) {
            ++s.stats.refused;
            return false;  // (units protected so far stay watched: still correct)
        }
        u.watched = true;
        ++s.stats.watched;
    }
    *generation = s.generation;
    return true;
#else
    (void)begin;
    (void)end;
    (void)generation;
    const std::lock_guard<std::mutex> guard(s.lock);
    ++s.stats.refused;
    return false;
#endif
}

bool written_since(uint64_t begin, uint64_t end, uint64_t generation) {
    if (end <= begin) return false;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    for (uint64_t k = begin / kUnit; k <= (end - 1) / kUnit; ++k) {
        const auto it = s.units.find(k);
        if (it == s.units.end() || !(it->second.watched || it->second.owned) || it->second.written > generation) return true;
    }
    return false;
}

void set_owner(Fetch fetch) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.owner = fetch;
}

bool own(uint64_t begin, uint64_t end, uint64_t* generation) {
    State& s = state();
#if defined(_WIN32)
    if (end <= begin || generation == nullptr || s.owner == nullptr) return false;
    const uint64_t first = begin / kUnit, last = (end - 1) / kUnit;
    if (!may_protect(s, first, last)) {
        const std::lock_guard<std::mutex> guard(s.lock);
        ++s.stats.refused;
        return false;
    }
    const std::lock_guard<std::mutex> guard(s.lock);
    for (uint64_t k = first; k <= last; ++k) {
        Unit& u = s.units[k];
        if (u.owned && u.readable) {  // (owned again whole: reads fault too)
            if (!protect(k, PAGE_NOACCESS)) {
                ++s.stats.refused;
                return false;
            }
            u.readable = false;
            continue;
        }
        if (u.owned) continue;
        const bool ok = u.watched ? region_is(k * kUnit, kUnit, PAGE_READONLY) : region_is(k * kUnit, kUnit, PAGE_READWRITE);
        if (!ok || os_writing(s, k) || !protect(k, PAGE_NOACCESS)) {
            ++s.stats.refused;
            return false;  // (units owned so far stay owned: still correct)
        }
        if (u.watched) --s.stats.watched;
        u.watched = false;
        u.owned = true;
        ++s.stats.owned;
    }
    *generation = s.generation;
    return true;
#else
    (void)begin;
    (void)end;
    (void)generation;
    const std::lock_guard<std::mutex> guard(s.lock);
    ++s.stats.refused;
    return false;
#endif
}

bool owned_since(uint64_t begin, uint64_t end, uint64_t generation) {
    if (end <= begin) return false;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    for (uint64_t k = begin / kUnit; k <= (end - 1) / kUnit; ++k) {
        const auto it = s.units.find(k);
        if (it == s.units.end() || !it->second.owned || it->second.written > generation) return false;
    }
    return true;
}

namespace {
// note_write with the lock held (given up while an owned unit is fetched).
void note_locked(State& s, std::unique_lock<std::mutex>& guard, uint64_t begin, uint64_t end) {
    (void)guard;  // (used where units can be owned)
    if (s.units.empty()) return;
    for (uint64_t k = begin / kUnit; k <= (end - 1) / kUnit; ++k) {
        auto it = s.units.find(k);
        if (it == s.units.end()) continue;
#if defined(_WIN32)
        // An owned unit gets its current bytes back before the OS writes part of it.
        // (Handed back readable, it is fetched again: a readable unit is always given back.)
        while (it->second.owned) {
            if (!release_owned(s, guard, k)) {
                guard.unlock();
                SwitchToThread();
                guard.lock();
            }
            it = s.units.find(k);
        }
#endif
        Unit& u = it->second;
        if (u.watched) {
#if defined(_WIN32)
            protect(k, PAGE_READWRITE);
#endif
            u.watched = false;
            --s.stats.watched;
            ++s.stats.noted;
        }
        bump(s, u);
    }
}
}  // namespace

void note_write(uint64_t begin, uint64_t end) {
    if (end <= begin) return;
    State& s = state();
    std::unique_lock<std::mutex> guard(s.lock);
    note_locked(s, guard, begin, end);
}

void begin_write(uint64_t begin, uint64_t end) {
    if (end <= begin) return;
    State& s = state();
    std::unique_lock<std::mutex> guard(s.lock);
    s.os_writes.emplace_back(begin / kUnit, (end - 1) / kUnit);  // (first: nothing protects it from here on)
    note_locked(s, guard, begin, end);
}

void end_write(uint64_t begin, uint64_t end) {
    if (end <= begin) return;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const std::pair<uint64_t, uint64_t> range{begin / kUnit, (end - 1) / kUnit};
    for (auto it = s.os_writes.begin(); it != s.os_writes.end(); ++it) {
        if (*it == range) {
            s.os_writes.erase(it);
            return;
        }
    }
}

void forget(uint64_t begin, uint64_t end) {
    if (end <= begin) return;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    if (s.units.empty()) return;
    for (uint64_t k = begin / kUnit; k <= (end - 1) / kUnit; ++k) {
        const auto it = s.units.find(k);
        if (it == s.units.end()) continue;
        if (it->second.watched) --s.stats.watched;
        if (it->second.owned) --s.stats.owned;
        if (it->second.hot) --s.stats.hot;
        it->second = Unit{};
        bump(s, it->second);
    }
}

uint64_t generation() { return state().published.load(std::memory_order_acquire); }

Stats stats() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.stats;
}

}  // namespace ps4::libkernel::guest_watch
