// Watching guest memory for CPU writes (see ps4/guest_watch.h). Our own design.

#include "ps4/guest_watch.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>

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
    uint64_t written = 0;  // generation of the last write recorded
    uint32_t faults = 0;
    bool watched = false;  // read-only, a write faults
    bool hot = false;
};

struct State {
    std::mutex lock;
    std::unordered_map<uint64_t, Unit> units;  // by unit index (address / kUnit)
    uint64_t generation = 1;
    std::atomic<uint64_t> published{1};  // `generation`, readable without the lock
    Stats stats;
    bool handler = false;
};

State& state() {
    static State* s = new State;  // lives for the whole process (the fault handler uses it)
    return *s;
}

#if defined(_WIN32)
// Whether [at, at + len) is one region of committed read-write memory.
bool read_write(uint64_t at, uint64_t len) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof mbi) == 0) return false;
    const uint64_t region_end = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
    return mbi.State == MEM_COMMIT && mbi.Protect == PAGE_READWRITE && region_end >= at + len;
}

bool protect(uint64_t unit, DWORD prot) {
    DWORD old = 0;
    return VirtualProtect(reinterpret_cast<void*>(unit * kUnit), kUnit, prot, &old) != 0;
}

// A write to a watched unit: recorded, the unit made writable, the write retried.
LONG CALLBACK on_fault(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2 || r->ExceptionInformation[0] != 1) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const uint64_t address = static_cast<uint64_t>(r->ExceptionInformation[1]);
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.units.find(address / kUnit);
    if (it == s.units.end()) return EXCEPTION_CONTINUE_SEARCH;
    Unit& u = it->second;
    if (!u.watched) {
        // Another thread's write made it writable between this fault and the lock.
        return read_write(address & ~(kUnit - 1), kUnit) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
    }
    if (!protect(it->first, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
    u.watched = false;
    u.written = ++s.generation;
    s.published.store(s.generation, std::memory_order_release);
    if (++u.faults >= kHotFaults) {
        u.hot = true;
        ++s.stats.hot;
    }
    ++s.stats.faults;
    --s.stats.watched;
    return EXCEPTION_CONTINUE_EXECUTION;
}
#endif

}  // namespace

bool watch(uint64_t begin, uint64_t end, uint64_t* generation) {
    State& s = state();
#if defined(_WIN32)
    if (end <= begin || generation == nullptr) return false;
    const uint64_t first = begin / kUnit, last = (end - 1) / kUnit;
    // Whole units are protected: all of them must be guest memory seen only here.
    if (!guest_single_view(first * kUnit, (last + 1 - first) * kUnit)) {
        const std::lock_guard<std::mutex> guard(s.lock);
        ++s.stats.refused;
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
        if (it != s.units.end() && it->second.hot) {
            ++s.stats.refused;
            return false;
        }
    }
    for (uint64_t k = first; k <= last; ++k) {
        Unit& u = s.units[k];
        if (u.watched) continue;
        if (!read_write(k * kUnit, kUnit) || !protect(k, PAGE_READONLY)) {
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
        if (it == s.units.end() || !it->second.watched || it->second.written > generation) return true;
    }
    return false;
}

void note_write(uint64_t begin, uint64_t end) {
    if (end <= begin) return;
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    if (s.units.empty()) return;
    for (uint64_t k = begin / kUnit; k <= (end - 1) / kUnit; ++k) {
        const auto it = s.units.find(k);
        if (it == s.units.end()) continue;
        Unit& u = it->second;
        if (u.watched) {
#if defined(_WIN32)
            protect(k, PAGE_READWRITE);
#endif
            u.watched = false;
            --s.stats.watched;
            ++s.stats.noted;
        }
        u.written = ++s.generation;
    s.published.store(s.generation, std::memory_order_release);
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
        if (it->second.hot) --s.stats.hot;
        it->second = Unit{};
        it->second.written = ++s.generation;
        s.published.store(s.generation, std::memory_order_release);
    }
}

uint64_t generation() { return state().published.load(std::memory_order_acquire); }

Stats stats() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.stats;
}

}  // namespace ps4::libkernel::guest_watch
