// ps4rl_replay: replays a frame capture (PS4RL_CAPTURE_FRAME, docs/gpu.md "Frame capture and
// replay") through libSceGnmDriver's command processor and renderer, with no game process.
//
//   ps4rl_replay <capture dir> [<output dir>]
//
// The capture's guest memory is mapped at its own addresses first - before any library of
// ours is loaded, so none of their allocations can take those addresses - then libSceGnmDriver
// is loaded and replays the captured submissions; each flip's display buffer is written as
// <output dir>/frame_<n>.png. The output directory defaults to replay_<time>_<pid> in the
// working directory, so several replays of one capture can run at once. PS4RL_* diagnostics
// apply as in a live run.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include "ps4/gnm_capture.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#  include <sys/mman.h>
#  include <unistd.h>
#endif

namespace capture = ps4::gnm::capture;

namespace {

int pid() {
#if defined(_WIN32)
    return static_cast<int>(GetCurrentProcessId());
#else
    return static_cast<int>(getpid());
#endif
}

void set_default(const char* name, const char* value) {
    if (std::getenv(name) != nullptr) return;
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 0);
#endif
}

// Maps [base, base + size) read-write, zeroed. False when any of it is taken.
bool map_region(uint64_t base, uint64_t size) {
#if defined(_WIN32)
    void* p = VirtualAlloc(reinterpret_cast<void*>(base), static_cast<SIZE_T>(size), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    return p == reinterpret_cast<void*>(base);
#else
    void* p = mmap(reinterpret_cast<void*>(base), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    return p == reinterpret_cast<void*>(base);
#endif
}

std::string occupant(uint64_t base) {
#if defined(_WIN32)
    MEMORY_BASIC_INFORMATION mbi{};
    char text[160] = "unknown";
    if (VirtualQuery(reinterpret_cast<const void*>(base), &mbi, sizeof mbi) != 0) {
        std::snprintf(text, sizeof text, "allocation at 0x%llx, region 0x%llx + 0x%llx, state 0x%lx, type 0x%lx",
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(mbi.AllocationBase)),
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(mbi.BaseAddress)),
                      static_cast<unsigned long long>(mbi.RegionSize), mbi.State, mbi.Type);
    }
    return text;
#else
    (void)base;
    return "see /proc/self/maps";
#endif
}

#if defined(_WIN32)
// A fault no handler of ours takes (the guest watch's handler takes its own pages first) is
// said, with the module it happened in, instead of the process vanishing without a word.
LONG WINAPI unhandled(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    char module[MAX_PATH] = "?";
    HMODULE m = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(r.ExceptionAddress), &m) && m != nullptr) {
        GetModuleFileNameA(m, module, sizeof module);
    }
    std::fprintf(stderr, "[ps4] replay: CRASH: exception 0x%08lx at 0x%llx (%s + 0x%llx), thread %lu", r.ExceptionCode,
                 static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(r.ExceptionAddress)), module,
                 static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(r.ExceptionAddress) - reinterpret_cast<uintptr_t>(m)),
                 GetCurrentThreadId());
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2) {
        std::fprintf(stderr, ", %s 0x%llx (not in the capture?)", r.ExceptionInformation[0] == 1 ? "writing" : "reading",
                     static_cast<unsigned long long>(r.ExceptionInformation[1]));
    }
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::fprintf(stderr, "usage: ps4rl_replay <capture dir> [<output dir>]\n");
        return 2;
    }
#if defined(_WIN32)
    SetUnhandledExceptionFilter(unhandled);
#endif
    const auto t0 = std::chrono::steady_clock::now();
    const std::string dir = argv[1];
    std::string out;
    if (argc == 3) {
        out = argv[2];
    } else {
        char stamp[32] = "replay";
        const std::time_t now = std::time(nullptr);
        if (const std::tm* tm = std::localtime(&now); tm != nullptr) std::strftime(stamp, sizeof stamp, "replay_%Y%m%d_%H%M%S", tm);
        out = std::string(stamp) + "_" + std::to_string(pid());
    }

    // 1. Guest memory at its addresses.
    uint64_t mapped = 0, loaded = 0;
    try {
        capture::MemoryReader memory(dir + "/" + capture::kMemoryFile);
        const auto& regions = memory.regions();
        for (const capture::Region& r : regions) {
            if (!map_region(r.base, r.size)) {
                std::fprintf(stderr, "[ps4] replay: cannot map guest memory 0x%llx + 0x%llx (%s); run again (address-space layout is random) "
                                     "or report the address\n",
                             static_cast<unsigned long long>(r.base), static_cast<unsigned long long>(r.size), occupant(r.base).c_str());
                return 1;
            }
            mapped += r.size;
        }
        loaded = memory.read_runs([&](std::size_t k, uint64_t offset, uint64_t) {
            return reinterpret_cast<void*>(static_cast<uintptr_t>(regions[k].base + offset));
        });
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[ps4] replay: %s\n", e.what());
        return 1;
    }
    const double load_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "[ps4] replay: guest memory mapped: %.0f MiB of data in %.0f MiB (%.2f s)\n", loaded / 1048576.0, mapped / 1048576.0,
                 load_s);

    // 2. The driver. Its draws are recorded on the replay's own threads, one queue at a time,
    // so the order is the same every time (the draw thread could interleave them otherwise).
    set_default("PS4RL_DRAW_THREAD", "0");
#if defined(_WIN32)
    HMODULE lib = LoadLibraryW(L"libSceGnmDriver.dll");
    if (lib == nullptr) {
        std::fprintf(stderr, "[ps4] replay: cannot load libSceGnmDriver.dll (error %lu; is the MinGW runtime on PATH?)\n", GetLastError());
        return 1;
    }
    auto entry = reinterpret_cast<capture::ReplayEntry>(reinterpret_cast<void*>(GetProcAddress(lib, capture::kReplayEntry)));
#else
    void* lib = dlopen("libSceGnmDriver.so", RTLD_NOW);
    if (lib == nullptr) {
        std::fprintf(stderr, "[ps4] replay: cannot load libSceGnmDriver.so: %s\n", dlerror());
        return 1;
    }
    auto entry = reinterpret_cast<capture::ReplayEntry>(dlsym(lib, capture::kReplayEntry));
#endif
    if (entry == nullptr) {
        std::fprintf(stderr, "[ps4] replay: libSceGnmDriver has no %s\n", capture::kReplayEntry);
        return 1;
    }
    const int rc = entry(dir.c_str(), out.c_str());
    const double total_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "[ps4] replay: %s in %.2f s; output in %s\n", rc == 0 ? "done" : "FAILED", total_s, out.c_str());
    std::fflush(stderr);
    std::fflush(stdout);
    // The driver's threads (renderer, pipeline compilers) are never joined: end here.
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(rc));
#endif
    std::_Exit(rc);
}
