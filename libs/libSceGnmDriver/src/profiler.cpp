// Sampling profiler for the GPU threads (profiler.hpp).
#include "profiler.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ps4::gnm::profiler {
namespace {

struct Counts {
    std::unordered_map<uint64_t, uint64_t> self, inclusive;  // function start -> samples
    std::unordered_map<uint64_t, uint64_t> own;               // the innermost function of this library
    std::map<std::pair<uint64_t, uint64_t>, uint64_t> callers;  // (own function, its caller here) -> samples
    std::map<std::pair<uint64_t, uint64_t>, uint64_t> callers2;  // (own function, the caller's caller) -> samples
    uint64_t samples = 0;
};

struct Registry {
    std::mutex lock;
    std::map<std::string, Counts> threads;  // by thread name
};

Registry& registry() {
    static Registry* r = new Registry;  // sampler threads outlive static destruction
    return *r;
}

#if defined(_WIN32)
// This library's image: samples in system code are charged to the function of ours that called it.
struct Image {
    uint64_t begin = 0, end = 0;
};
Image own_image() {
    HMODULE module = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&own_image), &module);
    const auto base = reinterpret_cast<uintptr_t>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    return {base, base + nt->OptionalHeader.SizeOfImage};
}

// The start of the function holding `pc` (its unwind entry), or `pc` itself without one.
uint64_t function_start(uint64_t pc) {
    DWORD64 base = 0;
    if (const RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(pc, &base, nullptr); f != nullptr) return base + f->BeginAddress;
    return pc;
}

void sample_loop(HANDLE thread, std::string name) {
    constexpr int kDepth = 32;
    for (;;) {
        Sleep(1);
        uint64_t pcs[kDepth];
        int n = 0;
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) return;  // the thread ended
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(thread, &ctx)) {
            // Only reads while the thread stands still: no allocation, no lock it could hold.
            while (n < kDepth && ctx.Rip != 0) {
                pcs[n++] = ctx.Rip;
                DWORD64 base = 0;
                if (const RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr); f != nullptr) {
                    void* handler_data = nullptr;
                    DWORD64 frame = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, const_cast<RUNTIME_FUNCTION*>(f), &ctx, &handler_data,
                                     &frame, nullptr);
                } else {
                    // A leaf function without an unwind entry: its return address is on top.
                    if (ctx.Rsp == 0) break;
                    ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
                    ctx.Rsp += 8;
                }
            }
        }
        ResumeThread(thread);
        if (n == 0) continue;
        uint64_t starts[kDepth];
        for (int i = 0; i < n; ++i) starts[i] = function_start(pcs[i]);
        static const Image image = own_image();
        int mine = 0;
        while (mine < n && (pcs[mine] < image.begin || pcs[mine] >= image.end)) ++mine;
        Registry& r = registry();
        const std::lock_guard<std::mutex> guard(r.lock);
        Counts& c = r.threads[name];
        ++c.samples;
        ++c.self[starts[0]];
        if (mine < n) {
            ++c.own[starts[mine]];
            int up = mine + 1;
            while (up < n && (pcs[up] < image.begin || pcs[up] >= image.end)) ++up;
            if (up < n) ++c.callers[{starts[mine], starts[up]}];
            int up2 = up + 1;
            while (up2 < n && (pcs[up2] < image.begin || pcs[up2] >= image.end)) ++up2;
            if (up2 < n) ++c.callers2[{starts[mine], starts[up2]}];
        }
        for (int i = 0; i < n; ++i) {
            if (std::find(starts, starts + i, starts[i]) == starts + i) ++c.inclusive[starts[i]];  // once per sample
        }
    }
}

std::string describe(uint64_t address) {
    HMODULE module = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(static_cast<uintptr_t>(address)), &module)) {
        GetModuleFileNameA(module, path, MAX_PATH);
    }
    const char* name = path;
    for (const char* p = path; *p != '\0'; ++p) {
        if (*p == '\\' || *p == '/') name = p + 1;
    }
    char out[MAX_PATH + 32];
    std::snprintf(out, sizeof out, "%s+0x%llx", name,
                  static_cast<unsigned long long>(address - reinterpret_cast<uintptr_t>(module)));
    return out;
}

using Ranked = std::vector<std::pair<uint64_t, uint64_t>>;
Ranked ranked(const std::unordered_map<uint64_t, uint64_t>& m) {
    Ranked v(m.begin(), m.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return v;
}

void report_thread(const std::string& name, const Counts& c, std::size_t count, std::vector<std::string>& lines) {
    const double samples = static_cast<double>(c.samples);
    char text[160];
    std::snprintf(text, sizeof text, "thread %s, %llu samples", name.c_str(), static_cast<unsigned long long>(c.samples));
    lines.emplace_back(text);
    // The most expensive functions by their own samples, then by samples anywhere on the stack
    // (the expensive callers), each listed once.
    const Ranked self = ranked(c.self), inclusive = ranked(c.inclusive);
    std::unordered_set<uint64_t> listed;
    auto line = [&](uint64_t f) {
        if (!listed.insert(f).second) return;
        const auto s = c.self.find(f);
        const auto i = c.inclusive.find(f);
        std::snprintf(text, sizeof text, "self %4.1f%% incl %4.1f%% ",
                      100.0 * static_cast<double>(s == c.self.end() ? 0 : s->second) / samples,
                      100.0 * static_cast<double>(i == c.inclusive.end() ? 0 : i->second) / samples);
        lines.push_back(text + describe(f));
    };
    const std::size_t first = lines.size();
    for (std::size_t i = 0; i < self.size() && i < count; ++i) line(self[i].first);
    for (std::size_t i = 0; i < inclusive.size() && lines.size() - first < 2 * count; ++i) line(inclusive[i].first);
    // Self samples with the system calls each function of this library makes counted as its own.
    const Ranked own = ranked(c.own);
    for (std::size_t i = 0; i < own.size() && i < count; ++i) {
        std::snprintf(text, sizeof text, "own  %4.1f%% ", 100.0 * static_cast<double>(own[i].second) / samples);
        lines.push_back(text + describe(own[i].first));
        // ... and where it is called from most.
        uint64_t caller = 0, most = 0;
        for (auto it = c.callers.lower_bound({own[i].first, 0}); it != c.callers.end() && it->first.first == own[i].first; ++it) {
            if (it->second > most) most = it->second, caller = it->first.second;
        }
        if (most > 0) {
            std::snprintf(text, sizeof text, "from %4.1f%% ", 100.0 * static_cast<double>(most) / samples);
            lines.push_back(text + describe(caller));
        }
        caller = 0, most = 0;
        for (auto it = c.callers2.lower_bound({own[i].first, 0}); it != c.callers2.end() && it->first.first == own[i].first; ++it) {
            if (it->second > most) most = it->second, caller = it->first.second;
        }
        if (most > 0) {
            std::snprintf(text, sizeof text, "from %4.1f%% ", 100.0 * static_cast<double>(most) / samples);
            lines.push_back(text + describe(caller));
        }
    }
}
#endif

}  // namespace

void sample_this_thread(const std::string& name) {
#if defined(_WIN32)
    static const bool on = [] {
        const char* v = std::getenv("PS4RL_PROFILE");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    if (!on) return;
    HANDLE self = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
        std::fprintf(stderr, "[ps4] PS4RL_PROFILE: cannot open thread %s to sample\n", name.c_str());
        return;
    }
    std::thread([self, name] { sample_loop(self, name); }).detach();
#else
    (void)name;
#endif
}

std::vector<std::string> take_report(std::size_t count) {
    std::vector<std::string> lines;
#if defined(_WIN32)
    std::map<std::string, Counts> threads;
    {
        Registry& r = registry();
        const std::lock_guard<std::mutex> guard(r.lock);
        threads.swap(r.threads);
    }
    for (const auto& [name, c] : threads) {
        if (c.samples > 0) report_thread(name, c, count, lines);
    }
#else
    (void)count;
#endif
    return lines;
}

}  // namespace ps4::gnm::profiler
