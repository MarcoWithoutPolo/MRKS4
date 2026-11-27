// Sampling profiler for the GPU threads (profiler.hpp).
#include "profiler.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// windows.h first
#include <tlhelp32.h>
#endif

namespace ps4::gnm::profiler {
namespace {

struct Counts {
    std::unordered_map<uint64_t, uint64_t> self, inclusive;  // function start -> samples
    std::unordered_map<uint64_t, uint64_t> own;               // the innermost function of this library
    std::map<std::pair<uint64_t, uint64_t>, uint64_t> callers;  // (own function, its caller here) -> samples
    std::map<std::pair<uint64_t, uint64_t>, uint64_t> callers2;  // (own function, the caller's caller) -> samples
    std::unordered_map<uint64_t, uint64_t> sites;  // the innermost address in this library (PS4RL_PROFILE=3: by line)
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
            ++c.sites[pcs[mine]];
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

// ---- every other thread (PS4RL_PROFILE=2): what the title's threads run or wait in ----
// Guest code has no unwind data, so these are not unwound: a sample is the program counter
// when it is in the title or one of the libraries here, and otherwise (a system call or wait)
// the first return address on the stack that lies in a library here - the function the title
// called that is waiting. Counted per thread.
struct Others {
    std::mutex lock;
    std::map<DWORD, std::unordered_map<uint64_t, uint64_t>> where;  // thread id -> place -> samples
    std::map<DWORD, uint64_t> samples;
    std::map<DWORD, std::map<std::pair<int, uint64_t>, uint64_t>> callers;  // of running samples: (depth, address) -> samples
};
Others& others() {
    static Others* o = new Others;
    return *o;
}
constexpr uint64_t kUnknownPlace = 1;  // system code, no caller of ours found
constexpr uint64_t kUnderSystem = 1ull << 63;

// The images next to the executable (the title and the libraries here), as address ranges.
std::vector<Image> local_images() {
    std::vector<Image> out;
    char exe[MAX_PATH] = "";
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string dir(exe);
    dir.erase(dir.find_last_of("\\/") + 1);
    HMODULE modules[1024];
    DWORD needed = 0;
    using Enum = BOOL(WINAPI*)(HANDLE, HMODULE*, DWORD, LPDWORD);
    const HMODULE kernel = GetModuleHandleA("kernel32.dll");
    const auto enumerate = reinterpret_cast<Enum>(reinterpret_cast<void*>(GetProcAddress(kernel, "K32EnumProcessModules")));
    if (enumerate == nullptr || !enumerate(GetCurrentProcess(), modules, sizeof modules, &needed)) return out;
    for (DWORD i = 0; i < needed / sizeof(HMODULE) && i < 1024; ++i) {
        char path[MAX_PATH] = "";
        GetModuleFileNameA(modules[i], path, MAX_PATH);
        if (_strnicmp(path, dir.c_str(), dir.size()) != 0) continue;
        const auto base = reinterpret_cast<uintptr_t>(modules[i]);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        out.push_back({base, base + nt->OptionalHeader.SizeOfImage});
    }
    return out;
}

void sample_others() {
    constexpr std::size_t kWords = 384;
    struct Shot {
        DWORD id;
        uint64_t pc;
        std::size_t words;
        uint64_t stack[kWords];
    };
    std::vector<Image> images = local_images();
    std::map<DWORD, HANDLE> threads;
    std::vector<Shot> shots(256);
    const DWORD self = GetCurrentThreadId(), process = GetCurrentProcessId();
    for (uint64_t tick = 0;; ++tick) {
        Sleep(5);
        if (tick % 200 == 0) {  // new threads and libraries, once a second
            images = local_images();
            const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snap != INVALID_HANDLE_VALUE) {
                THREADENTRY32 te{};
                te.dwSize = sizeof te;
                for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
                    if (te.th32OwnerProcessID != process || te.th32ThreadID == self || threads.count(te.th32ThreadID) != 0) continue;
                    const HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
                    if (h != nullptr) threads.emplace(te.th32ThreadID, h);
                }
                CloseHandle(snap);
            }
        }
        std::size_t taken = 0;
        for (auto it = threads.begin(); it != threads.end() && taken < shots.size();) {
            if (SuspendThread(it->second) == static_cast<DWORD>(-1)) {  // ended
                CloseHandle(it->second);
                it = threads.erase(it);
                continue;
            }
            Shot& shot = shots[taken];
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(it->second, &ctx) && ctx.Rip != 0) {
                // Only copies while the thread stands still (no allocation, no lock it could hold).
                shot.id = it->first;
                shot.pc = ctx.Rip;
                shot.words = 0;
                MEMORY_BASIC_INFORMATION mbi;
                if (ctx.Rsp != 0 && VirtualQuery(reinterpret_cast<const void*>(ctx.Rsp), &mbi, sizeof mbi) != 0 && mbi.State == MEM_COMMIT &&
                    (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) != 0 && (mbi.Protect & PAGE_GUARD) == 0) {
                    const uint64_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
                    const uint64_t from = (ctx.Rsp + 7) & ~uint64_t{7};
                    if (end > from) {
                        shot.words = std::min<std::size_t>(kWords, (end - from) / 8);
                        std::memcpy(shot.stack, reinterpret_cast<const void*>(from), shot.words * 8);
                    }
                }
                ++taken;
            }
            ResumeThread(it->second);
            ++it;
        }
        auto local = [&](uint64_t a) {
            for (const Image& im : images) {
                if (a >= im.begin && a < im.end) return true;
            }
            return false;
        };
        Others& o = others();
        const std::lock_guard<std::mutex> guard(o.lock);
        for (std::size_t i = 0; i < taken; ++i) {
            const Shot& shot = shots[i];
            // Bit 63 marks a place found on the stack: the thread was in system code under it.
            uint64_t place = kUnknownPlace;
            if (local(shot.pc)) {
                place = function_start(shot.pc);
                // Its callers, as far as the stack tells: the first three addresses there that
                // lie in an image here (return addresses, as a rule).
                int found = 0;
                for (std::size_t k = 0; k < shot.words && found < 3; ++k) {
                    if (!local(shot.stack[k])) continue;
                    ++o.callers[shot.id][{found, shot.stack[k]}];
                    ++found;
                }
            } else {
                for (std::size_t k = 0; k < shot.words; ++k) {
                    if (local(shot.stack[k])) {
                        place = function_start(shot.stack[k]) | kUnderSystem;
                        break;
                    }
                }
            }
            ++o.where[shot.id][place];
            ++o.samples[shot.id];
        }
    }
}

void report_others(std::size_t count, std::vector<std::string>& lines);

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
    // PS4RL_PROFILE=3: the innermost addresses in this library (the instruction running, or the
    // one after a call into system or driver code), for addr2line: the lines the time goes to.
    static const bool by_line = [] {
        const char* v = std::getenv("PS4RL_PROFILE");
        return v != nullptr && *v == '3';
    }();
    if (by_line) {
        const Ranked sites = ranked(c.sites);
        for (std::size_t i = 0; i < sites.size() && i < 80; ++i) {
            std::snprintf(text, sizeof text, "site %4.1f%% ", 100.0 * static_cast<double>(sites[i].second) / samples);
            lines.push_back(text + describe(sites[i].first));
        }
    }
}

void report_others(std::size_t count, std::vector<std::string>& lines) {
    std::map<DWORD, std::unordered_map<uint64_t, uint64_t>> where;
    std::map<DWORD, uint64_t> samples;
    std::map<DWORD, std::map<std::pair<int, uint64_t>, uint64_t>> callers;
    {
        Others& o = others();
        const std::lock_guard<std::mutex> guard(o.lock);
        where.swap(o.where);
        samples.swap(o.samples);
        callers.swap(o.callers);
    }
    char text[160];
    for (const auto& [id, places] : where) {
        const double n = static_cast<double>(samples[id]);
        // Threads that only wait in one place say little: those under a tenth busy or waiting
        // in several places are listed, the others in a line.
        const Ranked top = ranked(places);
        std::snprintf(text, sizeof text, "other thread %lu, %llu samples", static_cast<unsigned long>(id),
                      static_cast<unsigned long long>(samples[id]));
        lines.emplace_back(text);
        for (std::size_t i = 0; i < top.size() && i < count; ++i) {
            if (100.0 * static_cast<double>(top[i].second) / n < 2.0) break;
            // "at": running there; "in": in system code (waiting, as a rule) called from there.
            const bool under = (top[i].first & kUnderSystem) != 0;
            std::snprintf(text, sizeof text, "%s   %4.1f%% ", under ? "in" : "at", 100.0 * static_cast<double>(top[i].second) / n);
            lines.push_back(text + (top[i].first == kUnknownPlace ? std::string("system code (no caller here found)")
                                                                    : describe(top[i].first & ~kUnderSystem)));
        }
        // The commonest addresses at each of the first three stack depths of its running samples.
        for (int depth = 0; depth < 3; ++depth) {
            std::vector<std::pair<uint64_t, uint64_t>> at_depth;
            for (const auto& [key, n_samples] : callers[id]) {
                if (key.first == depth) at_depth.emplace_back(key.second, n_samples);
            }
            std::sort(at_depth.begin(), at_depth.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
            for (std::size_t i = 0; i < at_depth.size() && i < 2; ++i) {
                if (100.0 * static_cast<double>(at_depth[i].second) / n < 5.0) break;
                std::snprintf(text, sizeof text, "up%d  %4.1f%% ", depth + 1, 100.0 * static_cast<double>(at_depth[i].second) / n);
                lines.push_back(text + describe(at_depth[i].first));
            }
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
    // PS4RL_PROFILE=2: the other threads as well (the title's own), started once.
    static const bool all = [] {
        const char* v = std::getenv("PS4RL_PROFILE");
        if (v == nullptr || *v != '2') return false;
        std::thread(sample_others).detach();
        return true;
    }();
    (void)all;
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
    report_others(6, lines);
#else
    (void)count;
#endif
    return lines;
}

}  // namespace ps4::gnm::profiler
