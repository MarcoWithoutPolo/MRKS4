// libc: hand-written functions. Generated stubs live in libc_stubs.gen.cpp.

#include "ps4/libc.h"

#include <cfloat>
#include <condition_variable>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <string>
#include <vector>

namespace {

// Owned copies of "NAME=value" strings plus the NULL-terminated pointer table the guest sees.
struct Environment {
    std::mutex lock;
    std::vector<std::string> entries;
    std::vector<char*> table{nullptr};

    void rebuild() {
        table.clear();
        for (auto& e : entries) table.push_back(e.data());
        table.push_back(nullptr);
    }
};

Environment& env() {
    static Environment e;
    return e;
}

// One list for atexit and __cxa_atexit: the C++ ABI requires a single LIFO order.
struct ExitHandler {
    ps4::libc::GuestVoidFn plain = nullptr;  // atexit: fn()
    ps4::libc::GuestArgFn with_arg = nullptr;  // __cxa_atexit: fn(arg)
    void* arg = nullptr;
    void* dso = nullptr;
};

struct AtExit {
    std::mutex lock;
    std::vector<ExitHandler> handlers;
};

AtExit& at_exit() {
    static AtExit a;
    return a;
}

// Guards whose initializer is running, and on which thread. One lock for all guards:
// static initialization is rare and short, so contention does not matter.
struct Guards {
    std::mutex lock;
    std::condition_variable changed;
    std::map<uint64_t*, std::thread::id> in_progress;
};

Guards& guards() {
    static Guards g;
    return g;
}

bool guard_done(const uint64_t* guard) {
    return __atomic_load_n(reinterpret_cast<const uint8_t*>(guard), __ATOMIC_ACQUIRE) != 0;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libc {

void _init_env() {
    Environment& e = env();
    const std::lock_guard<std::mutex> guard(e.lock);
    e.entries.clear();  // PS4 processes start without environment variables
    e.rebuild();
}

char** environment() { return env().table.data(); }

int32_t atexit(GuestVoidFn fn) {
    if (fn == nullptr) return -1;
    AtExit& a = at_exit();
    const std::lock_guard<std::mutex> guard(a.lock);
    a.handlers.push_back(ExitHandler{fn, nullptr, nullptr, nullptr});
    return 0;
}

int32_t cxa_atexit(GuestArgFn fn, void* arg, void* dso_handle) {
    if (fn == nullptr) return -1;
    AtExit& a = at_exit();
    const std::lock_guard<std::mutex> guard(a.lock);
    a.handlers.push_back(ExitHandler{nullptr, fn, arg, dso_handle});
    return 0;
}

void run_atexit_handlers() {
    AtExit& a = at_exit();
    for (;;) {
        ExitHandler h;
        {
            const std::lock_guard<std::mutex> guard(a.lock);  // not held while guest code runs
            if (a.handlers.empty()) return;
            h = a.handlers.back();
            a.handlers.pop_back();
        }
        if (h.plain != nullptr) {
            h.plain();
        } else {
            h.with_arg(h.arg);
        }
    }
}

int32_t cxa_guard_acquire(uint64_t* guard) {
    if (guard_done(guard)) return 0;
    Guards& g = guards();
    std::unique_lock<std::mutex> lk(g.lock);
    const auto self = std::this_thread::get_id();
    for (;;) {
        if (guard_done(guard)) return 0;
        const auto it = g.in_progress.find(guard);
        if (it == g.in_progress.end()) {
            g.in_progress.emplace(guard, self);
            return 1;  // the caller initializes, then calls release (or abort)
        }
        if (it->second == self) {
            throw std::runtime_error("__cxa_guard_acquire: recursive initialization of a "
                                     "function-local static (would deadlock)");
        }
        g.changed.wait(lk);
    }
}

void cxa_guard_release(uint64_t* guard) {
    Guards& g = guards();
    {
        const std::lock_guard<std::mutex> lk(g.lock);
        __atomic_store_n(reinterpret_cast<uint8_t*>(guard), uint8_t{1}, __ATOMIC_RELEASE);
        g.in_progress.erase(guard);
    }
    g.changed.notify_all();
}

void cxa_guard_abort(uint64_t* guard) {
    Guards& g = guards();
    {
        const std::lock_guard<std::mutex> lk(g.lock);
        g.in_progress.erase(guard);
    }
    g.changed.notify_all();
}

}  // namespace ps4::libc

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API void PS4_SYSV_ABI ps4__init_env(void) {
    ps4::guest_call<&ps4::libc::_init_env>("_init_env");
}
PS4_REGISTER_NID("bzQExy189ZI", "_init_env", ps4__init_env);

PS4_API int32_t PS4_SYSV_ABI ps4_atexit(ps4::libc::GuestVoidFn fn) {
    return ps4::guest_call<&ps4::libc::atexit>("atexit", fn);
}
PS4_REGISTER_NID("8G2LB+A3rzg", "atexit", ps4_atexit);

PS4_API int32_t PS4_SYSV_ABI ps4___cxa_atexit(ps4::libc::GuestArgFn fn, void* arg, void* dso_handle) {
    return ps4::guest_call<&ps4::libc::cxa_atexit>("__cxa_atexit", fn, arg, dso_handle);
}
PS4_REGISTER_NID("tsvEmnenz48", "__cxa_atexit", ps4___cxa_atexit);

PS4_API int32_t PS4_SYSV_ABI ps4___cxa_guard_acquire(uint64_t* guard) {
    return ps4::guest_call<&ps4::libc::cxa_guard_acquire>("__cxa_guard_acquire", guard);
}
PS4_REGISTER_NID("3GPpjQdAMTw", "__cxa_guard_acquire", ps4___cxa_guard_acquire);

PS4_API void PS4_SYSV_ABI ps4___cxa_guard_release(uint64_t* guard) {
    ps4::guest_call<&ps4::libc::cxa_guard_release>("__cxa_guard_release", guard);
}
PS4_REGISTER_NID("9rAeANT2tyE", "__cxa_guard_release", ps4___cxa_guard_release);

PS4_API void PS4_SYSV_ABI ps4___cxa_guard_abort(uint64_t* guard) {
    ps4::guest_call<&ps4::libc::cxa_guard_abort>("__cxa_guard_abort", guard);
}
PS4_REGISTER_NID("2emaaluWzUw", "__cxa_guard_abort", ps4___cxa_guard_abort);

// ---- Data exports ------------------------------------------------------------------
PS4_API ps4::libc::FloatTraits<float> ps4__Flt = {
    FLT_DIG, FLT_MANT_DIG, FLT_MAX_10_EXP, FLT_MAX_EXP, FLT_MIN_10_EXP, FLT_MIN_EXP, {0, 0},
    {FLT_EPSILON}, {FLT_MAX}, {FLT_MIN}};
PS4_REGISTER_DATA("+SeQg8c1WC0", "_Flt", ps4__Flt);

PS4_API ps4::libc::FloatTraits<double> ps4__Dbl = {
    DBL_DIG, DBL_MANT_DIG, DBL_MAX_10_EXP, DBL_MAX_EXP, DBL_MIN_10_EXP, DBL_MIN_EXP, {0, 0},
    {DBL_EPSILON}, {DBL_MAX}, {DBL_MIN}};
PS4_REGISTER_DATA("e+hi-tOrDZU", "_Dbl", ps4__Dbl);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libc)
