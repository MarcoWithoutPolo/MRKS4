// Survey mode: the process-wide table of PS4_UNIMPLEMENTED stubs and unresolved imports that
// were answered with a failure value instead of aborting (ps4/survey.h, docs/survey.md).

#include "ps4/survey.h"

#include "ps4/libkernel.h"  // thread_may_block

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;
const Clock::time_point g_start = Clock::now();  // libkernel load, i.e. process start

/// Every hit is logged up to this count, then only at powers of two (the summary has the
/// exact count). Keeps a stub that is polled every frame from flooding stderr.
constexpr std::uint64_t kLogEveryHitUpTo = 100;

struct Entry {
    std::string key;    ///< "lib::name (NID)"
    std::string kind;   ///< "stub" or "unresolved import"
    std::string via;    ///< guest entry it was first reached through, if not the function
    std::uint64_t hits = 0;
    std::size_t order = 0;  ///< 1 = first function seen
    double first_s = 0;     ///< seconds after process start
};

struct Hub {
    std::timed_mutex mu;
    std::vector<Entry> entries;
    std::unordered_map<std::string, std::size_t> index;
    std::uint64_t total = 0;
    bool dirty = false;
};

/// Never destroyed: the table must stay usable from atexit handlers and FATAL paths.
Hub& hub() {
    static Hub* h = new Hub;
    return *h;
}

std::atomic<int> g_enabled{-1};  // -1: PS4RL_SURVEY not read yet
std::once_flag g_started;
std::once_flag g_crash_handler;
bool g_crash_written = false;           // guarded by Hub::mu
std::atomic<std::uint64_t> g_crash_writes{0};

double seconds_since_start() {
    return std::chrono::duration<double>(Clock::now() - g_start).count();
}

unsigned interval_seconds() {
    const char* v = std::getenv("PS4RL_SURVEY_INTERVAL");
    if (v == nullptr || *v == '\0') return 5;
    return static_cast<unsigned>(std::strtoul(v, nullptr, 10));
}

bool should_log(std::uint64_t n) { return n <= kLogEveryHitUpTo || (n & (n - 1)) == 0; }

/// Locks the hub, giving up after a while: the FATAL path may run while another thread
/// (or this one) holds the lock, and must not hang the process.
struct HubLock {
    std::unique_lock<std::timed_mutex> lock;
    HubLock() : lock(hub().mu, std::chrono::seconds(2)) {}
    explicit operator bool() const { return lock.owns_lock(); }
};

std::string summary_locked(const Hub& h, const std::string& reason) {
    char line[512];
    std::string out;
    std::snprintf(line, sizeof line,
                  "ps4-relinker survey (PS4RL_SURVEY) - %s\n"
                  "%.2f s after start: %zu function(s), %llu call(s) let through\n\n",
                  reason.c_str(), seconds_since_start(), h.entries.size(),
                  static_cast<unsigned long long>(h.total));
    out += line;
    out +=
        "!! UNRELIABLE PAST THE FIRST ENTRY. Survey mode answered every call below with a\n"
        "!! made-up failure value (0xBAD5BAD5 / nullptr / false / -1.0) instead of aborting.\n"
        "!! Entry #1 is where a normal run stops; every later entry ran on fake results and may\n"
        "!! be caused by them, and blockers further on may be missing. Normal runs still abort.\n\n";
    if (h.entries.empty()) {
        out += "(no unimplemented function or unresolved import was called)\n";
        return out;
    }
    out += "in first-seen order:\n    #   first s        hits  function\n";
    for (const Entry& e : h.entries) {
        std::snprintf(line, sizeof line, "%5zu %9.2f %11llu  %s", e.order, e.first_s,
                      static_cast<unsigned long long>(e.hits), e.key.c_str());
        out += line;
        if (e.kind != "stub") out += "  [" + e.kind + "]";
        if (!e.via.empty()) out += "  via " + e.via;
        out += '\n';
    }
    std::vector<const Entry*> by_hits;
    for (const Entry& e : h.entries) by_hits.push_back(&e);
    std::stable_sort(by_hits.begin(), by_hits.end(),
                     [](const Entry* a, const Entry* b) { return a->hits > b->hits; });
    out += "\nby hits:\n       hits      #  function\n";
    for (const Entry* e : by_hits) {
        std::snprintf(line, sizeof line, "%11llu %6zu  %s\n",
                      static_cast<unsigned long long>(e->hits), e->order, e->key.c_str());
        out += line;
    }
    return out;
}

bool write_file(const std::string& path, const std::string& text) {
    const std::string tmp = path + ".tmp";
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (f == nullptr) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fclose(f) != 0 || !ok) return false;
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);  // replaces an existing summary
    return !ec;
}

bool write_summary_locked(Hub& h, const std::string& reason) {
    h.dirty = false;
    return write_file(ps4::libkernel::survey::summary_path(), summary_locked(h, reason));
}

void at_exit() {
    try {
        HubLock lock;
        if (!lock) return;
        Hub& h = hub();
        const std::string text = summary_locked(h, "process exit");
        const std::string path = ps4::libkernel::survey::summary_path();
        h.dirty = false;
        const bool ok = write_file(path, text);
        std::fprintf(stderr, "[ps4] SURVEY: summary%s %s\n%s", ok ? " written to" : " NOT written to",
                     path.c_str(), text.c_str());
        std::fflush(stderr);
    } catch (...) {
    }
}

#if defined(_WIN32)
/// Exceptions that kill the process unless something handles them. Not: C++ exceptions,
/// breakpoints, guard pages, and stack overflow (no stack left to write a summary with).
bool is_crash_code(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_INT_OVERFLOW:
        case EXCEPTION_DATATYPE_MISALIGNMENT:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        case EXCEPTION_FLT_INVALID_OPERATION:
        case EXCEPTION_FLT_OVERFLOW:
        case EXCEPTION_FLT_UNDERFLOW:
        case EXCEPTION_FLT_STACK_CHECK:
        case EXCEPTION_FLT_DENORMAL_OPERAND:
        case EXCEPTION_FLT_INEXACT_RESULT:
        case EXCEPTION_NONCONTINUABLE_EXCEPTION:
            return true;
        default:
            return false;
    }
}

/// Last in the vectored handler chain (guest_watch's handler, registered first, has already
/// taken its own faults). Writes the summary and lets handling go on: the process still dies
/// as it would have. A crash in guest code never reaches an unhandled-exception filter
/// (guest frames have no unwind info), so this is the one place that sees it.
LONG CALLBACK on_crash(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    if (is_crash_code(r->ExceptionCode)) {
        ps4::libkernel::survey::crash(r->ExceptionCode,
                                      static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(r->ExceptionAddress)));
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void periodic(unsigned every) {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(every));
        try {
            HubLock lock;
            if (lock && hub().dirty) {
                write_summary_locked(hub(), "running; rewritten every " + std::to_string(every) +
                                                " s while new calls come in");
            }
        } catch (...) {
        }
    }
}

}  // namespace

namespace ps4::libkernel::survey {

bool enabled() {
    int v = g_enabled.load(std::memory_order_relaxed);
    if (v < 0) {
        const char* env = std::getenv("PS4RL_SURVEY");
        v = (env != nullptr && *env != '\0' && std::strcmp(env, "0") != 0) ? 1 : 0;
        g_enabled.store(v, std::memory_order_relaxed);
    }
    return v != 0;
}

void set_enabled(bool on) { g_enabled.store(on ? 1 : 0, std::memory_order_relaxed); }

void start() {
    if (!enabled()) return;
    std::call_once(g_started, [] {
        const unsigned every = interval_seconds();
        std::fprintf(stderr,
                     "[ps4] SURVEY: mode on (PS4RL_SURVEY). Unimplemented functions and "
                     "unresolved imports return a failure value instead of aborting; only the "
                     "first one is reliable. Summary: %s (at exit, FATAL or crash%s)\n",
                     summary_path().c_str(),
                     every != 0 ? (", and every " + std::to_string(every) + " s").c_str() : "");
        std::fflush(stderr);
        {
            HubLock lock;
            if (lock) write_summary_locked(hub(), "started, nothing called yet");
        }
        std::atexit(at_exit);
        install_crash_handler();
        if (every != 0) std::thread(periodic, every).detach();
    });
}

bool install_crash_handler() {
#if defined(_WIN32)
    static bool installed = false;
    std::call_once(g_crash_handler, [] {
        // 0: called after every handler already registered or registered later with 1
        // (guest_watch); this one only looks and never handles anything.
        installed = AddVectoredExceptionHandler(0, on_crash) != nullptr;
    });
    return installed;
#else
    return false;  // (no signal handler yet: a crash leaves the last periodic summary)
#endif
}

bool crash(std::uint32_t code, std::uint64_t address) {
    if (!enabled()) return false;
    try {
        HubLock lock;
        if (!lock) return false;
        Hub& h = hub();
        // Once, and again only for calls recorded since: a fault something later handles
        // (first-chance) must not use up the write the real crash needs.
        if (g_crash_written && !h.dirty) return false;
        g_crash_written = true;
        char why[96];
        std::snprintf(why, sizeof why, "crash: 0x%08X at 0x%llX", static_cast<unsigned>(code),
                      static_cast<unsigned long long>(address));
        const bool ok = write_summary_locked(h, why);
        g_crash_writes.fetch_add(1, std::memory_order_relaxed);
        std::fprintf(stderr, "[ps4] SURVEY: summary%s %s (%s)\n", ok ? " written to" : " NOT written to",
                     summary_path().c_str(), why);
        std::fflush(stderr);
        return ok;
    } catch (...) {
        return false;
    }
}

std::uint64_t crash_writes() { return g_crash_writes.load(std::memory_order_relaxed); }

void record(const std::string& key, const std::string& kind, const std::string& entry) {
    std::uint64_t n = 0;
    std::size_t order = 0;
    {
        HubLock lock;
        if (!lock) return;
        Hub& h = hub();
        auto [it, inserted] = h.index.emplace(key, h.entries.size());
        if (inserted) {
            Entry e;
            e.key = key;
            e.kind = kind;
            e.order = h.entries.size() + 1;
            e.first_s = seconds_since_start();
            // "via" only when reached through another function's entry point.
            if (!entry.empty() && key.find("::" + entry + " (") == std::string::npos) e.via = entry;
            h.entries.push_back(std::move(e));
        }
        Entry& e = h.entries[it->second];
        n = ++e.hits;
        order = e.order;
        ++h.total;
        h.dirty = true;
    }
    if (should_log(n)) {
        std::fprintf(stderr, "[ps4] SURVEY: UNIMPLEMENTED: %s%s%s -> failure value to the guest (#%zu, hit %llu)%s\n",
                     key.c_str(), kind == "stub" ? "" : " [unresolved import]",
                     entry.empty() || key.find("::" + entry + " (") != std::string::npos
                         ? ""
                         : (" via " + entry).c_str(),
                     order, static_cast<unsigned long long>(n),
                     n == kLogEveryHitUpTo ? "; further hits logged at 128, 256, ..." : "");
        std::fflush(stderr);
    }
}

std::uint64_t hits(const std::string& key) {
    HubLock lock;
    if (!lock) return 0;
    const auto it = hub().index.find(key);
    return it == hub().index.end() ? 0 : hub().entries[it->second].hits;
}

std::size_t distinct() {
    HubLock lock;
    return lock ? hub().entries.size() : 0;
}

void reset() {
    HubLock lock;
    if (!lock) return;
    hub().entries.clear();
    hub().index.clear();
    hub().total = 0;
    hub().dirty = false;
    g_crash_written = false;
}

std::string summary(const std::string& reason) {
    HubLock lock;
    if (!lock) return "survey summary unavailable (table locked)\n";
    return summary_locked(hub(), reason);
}

std::string summary_path() {
    const char* v = std::getenv("PS4RL_SURVEY_FILE");
    return v != nullptr && *v != '\0' ? std::string(v) : std::string("ps4rl_survey.txt");
}

bool write_summary(const std::string& reason) {
    HubLock lock;
    return lock && write_summary_locked(hub(), reason);
}

}  // namespace ps4::libkernel::survey

// ---- Exports for ps4/common.hpp (host ABI, never throw) ----
extern "C" {

PS4_KERNEL_API int ps4_survey_enabled(void) {
    return ps4::libkernel::survey::enabled() ? 1 : 0;
}

PS4_KERNEL_API void ps4_survey_hit(const char* library, const char* function, const char* nid,
                                   const char* entry) {
    // A failed call is where a new thread's run stops matching the console: let its creator go.
    ps4::libkernel::thread_may_block();
    try {
        const char* fn = function != nullptr ? function : "?";
        const std::string key = library != nullptr
                                    ? std::string(library) + "::" + fn + " (" +
                                          (nid != nullptr ? nid : "?") + ")"
                                    : std::string(fn);
        ps4::libkernel::survey::record(key, library != nullptr ? "stub" : "unresolved import",
                                       entry != nullptr ? entry : "");
    } catch (...) {
    }
}

PS4_KERNEL_API void ps4_survey_flush(const char* reason) {
    try {
        const std::string why = reason != nullptr ? reason : "flush";
        const bool ok = ps4::libkernel::survey::write_summary(why);
        std::fprintf(stderr, "[ps4] SURVEY: summary%s %s (%s)\n", ok ? " written to" : " NOT written to",
                     ps4::libkernel::survey::summary_path().c_str(), why.c_str());
        std::fflush(stderr);
    } catch (...) {
    }
}

}  // extern "C"
