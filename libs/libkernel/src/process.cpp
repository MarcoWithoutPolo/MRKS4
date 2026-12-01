// libkernel: the process as a whole — ending it (_exit, a failed stack check, a raised debug
// exception), its resource usage (getrusage), locking memory (sceKernelMlock), printing a
// backtrace, and the program name (__progname).
//
// FreeBSD conventions (the PS4 kernel is FreeBSD-derived): struct rusage is two timevals and
// fourteen longs (144 bytes on amd64); RUSAGE_SELF = 0, RUSAGE_CHILDREN = -1, RUSAGE_THREAD = 1.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <psapi.h>
#else
#  include <sys/resource.h>
#endif

#include "ps4/libkernel.h"

namespace ps4::libkernel {
namespace {

std::string hex32(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08X", v);
    return buf;
}

#if defined(_WIN32)
KernelRusage::Timeval to_timeval(const FILETIME& ft) {
    const uint64_t t100ns = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return {static_cast<int64_t>(t100ns / 10'000'000), static_cast<int64_t>(t100ns % 10'000'000 / 10)};
}
#endif

}  // namespace

[[noreturn]] void posix__exit(int32_t status) {
    std::fprintf(stderr, "[ps4] the title ended the process: _exit(%d)\n", status);
    if (ps4_survey_enabled() != 0) ps4_survey_flush("the title called _exit");
    std::fflush(nullptr);  // host streams only; the guest's stdio buffers are its own libc's
    std::_Exit(status);
}

void stack_chk_fail() {
    throw std::runtime_error("__stack_chk_fail: the title's stack protector found a smashed stack frame");
}

void sceKernelDebugRaiseException(uint32_t error_code, uint32_t arg) {
    throw std::runtime_error("sceKernelDebugRaiseException(" + hex32(error_code) + ", " + hex32(arg) +
                             "): the title raised a debug exception (its fatal-error path)");
}

void sceKernelDebugRaiseExceptionOnReleaseMode(uint32_t error_code, uint32_t arg) {
    throw std::runtime_error("sceKernelDebugRaiseExceptionOnReleaseMode(" + hex32(error_code) + ", " + hex32(arg) +
                             "): the title raised a debug exception (its fatal-error path)");
}

int32_t getrusage(int32_t who, KernelRusage* usage) {
    if (who != kRusageSelf && who != kRusageChildren && who != kRusageThread) {
        *errno_location() = kEINVAL;
        return -1;
    }
    if (usage == nullptr) {
        *errno_location() = kEFAULT;
        return -1;
    }
    *usage = KernelRusage{};
    if (who == kRusageChildren) return 0;  // a title has no child processes
#if defined(_WIN32)
    FILETIME created{}, exited{}, kernel{}, user{};
    const BOOL ok = who == kRusageThread ? GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)
                                         : GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    if (ok) {
        usage->ru_utime = to_timeval(user);
        usage->ru_stime = to_timeval(kernel);
    }
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof pmc;
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) {
        usage->ru_maxrss = static_cast<int64_t>(pmc.PeakWorkingSetSize / 1024);  // kilobytes, as FreeBSD
        if (who == kRusageSelf) usage->ru_minflt = static_cast<int64_t>(pmc.PageFaultCount);
    }
#else
    rusage host{};
    if (::getrusage(who == kRusageThread ? RUSAGE_THREAD : RUSAGE_SELF, &host) == 0) {
        usage->ru_utime = {host.ru_utime.tv_sec, host.ru_utime.tv_usec};
        usage->ru_stime = {host.ru_stime.tv_sec, host.ru_stime.tv_usec};
        usage->ru_maxrss = host.ru_maxrss;
        usage->ru_minflt = host.ru_minflt;
        usage->ru_majflt = host.ru_majflt;
        usage->ru_nvcsw = host.ru_nvcsw;
        usage->ru_nivcsw = host.ru_nivcsw;
    }
#endif
    return 0;
}

int32_t sceKernelMlock(const void* addr, uint64_t len) {
    // Locking only keeps pages resident; whether the host pages them out is invisible to the
    // title (timing aside). The range is checked as the kernel would: it must not wrap.
    const auto start = reinterpret_cast<uintptr_t>(addr);
    if (len != 0 && start + len < start) return static_cast<int32_t>(kSceKernelErrorBase | kEINVAL);
    return PS4_OK;
}

std::vector<uint64_t> code_addresses_on_stack(const void* stack, uint64_t bytes, std::size_t max_count) {
    std::vector<uint64_t> found;
#if defined(_WIN32)
    struct Range {
        uintptr_t begin, end;
    };
    std::vector<Range> code;
    const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (base == nullptr) return found;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s) {
        if ((s->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) continue;
        code.push_back({reinterpret_cast<uintptr_t>(base) + s->VirtualAddress,
                        reinterpret_cast<uintptr_t>(base) + s->VirtualAddress + s->Misc.VirtualSize});
    }
    const auto at = reinterpret_cast<uintptr_t>(stack) & ~uintptr_t{7};
    for (uint64_t off = 0; off + 8 <= bytes && found.size() < max_count; off += 8) {
        const uint64_t v = *reinterpret_cast<const uint64_t*>(at + off);
        for (const Range& r : code) {
            if (v >= r.begin && v < r.end) {
                found.push_back(v);
                break;
            }
        }
    }
#else
    (void)stack;
    (void)bytes;
    (void)max_count;
#endif
    return found;
}

void sceKernelPrintBacktraceWithModuleInfo() {
    // Guest frames carry no unwind information, so (as the crash report does) the stack is
    // scanned for values that point into the executable's code: likely return addresses.
    volatile uint64_t marker = 0;
    const void* sp = const_cast<const uint64_t*>(&marker);
    uint64_t bytes = 64 * 1024;
#if defined(_WIN32)
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(sp, &mbi, sizeof mbi) != 0) {
        const auto end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        bytes = std::min<uint64_t>(bytes, end - reinterpret_cast<uintptr_t>(sp));
    }
#endif
    const auto addrs = code_addresses_on_stack(sp, bytes, 48);
    std::string text = "[ps4] sceKernelPrintBacktraceWithModuleInfo: code addresses on the stack (likely return "
                       "addresses, innermost first):";
    char buf[32];
    for (std::size_t i = 0; i < addrs.size(); ++i) {
        std::snprintf(buf, sizeof buf, "%s0x%llX", i % 8 == 0 ? "\n[ps4]   " : " ",
                      static_cast<unsigned long long>(addrs[i]));
        text += buf;
    }
    if (addrs.empty()) text += " (none found)";
    std::fprintf(stderr, "%s\n", text.c_str());
    std::fflush(stderr);
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
namespace k = ps4::libkernel;

extern "C" {

PS4_API void PS4_SYSV_ABI ps4__exit(int32_t status) {
    // Not through guest_call: _exit never returns and throws nothing.
    k::posix__exit(status);
}
PS4_REGISTER_NID("6Z83sYWFlA8", "_exit", ps4__exit);

PS4_API void PS4_SYSV_ABI ps4___stack_chk_fail(void) {
    ps4::guest_call<&k::stack_chk_fail>("__stack_chk_fail");
}
PS4_REGISTER_NID("Ou3iL1abvng", "__stack_chk_fail", ps4___stack_chk_fail);

PS4_API void PS4_SYSV_ABI sceKernelDebugRaiseException(uint32_t error_code, uint32_t arg) {
    ps4::guest_call<&k::sceKernelDebugRaiseException>("sceKernelDebugRaiseException", error_code, arg);
}
PS4_REGISTER_NID("OMDRKKAZ8I4", "sceKernelDebugRaiseException", sceKernelDebugRaiseException);

PS4_API void PS4_SYSV_ABI sceKernelDebugRaiseExceptionOnReleaseMode(uint32_t error_code, uint32_t arg) {
    ps4::guest_call<&k::sceKernelDebugRaiseExceptionOnReleaseMode>("sceKernelDebugRaiseExceptionOnReleaseMode",
                                                                   error_code, arg);
}
PS4_REGISTER_NID("zE-wXIZjLoM", "sceKernelDebugRaiseExceptionOnReleaseMode", sceKernelDebugRaiseExceptionOnReleaseMode);

PS4_API int32_t PS4_SYSV_ABI ps4_getrusage(int32_t who, k::KernelRusage* usage) {
    return ps4::guest_call<&k::getrusage>("getrusage", who, usage);
}
PS4_REGISTER_NID("hHlZQUnlxSM", "getrusage", ps4_getrusage);

PS4_API int32_t PS4_SYSV_ABI sceKernelMlock(const void* addr, uint64_t len) {
    return ps4::guest_call<&k::sceKernelMlock>("sceKernelMlock", addr, len);
}
PS4_REGISTER_NID("3k6kx-zOOSQ", "sceKernelMlock", sceKernelMlock);

PS4_API void PS4_SYSV_ABI sceKernelPrintBacktraceWithModuleInfo(void) {
    ps4::guest_call<&k::sceKernelPrintBacktraceWithModuleInfo>("sceKernelPrintBacktraceWithModuleInfo");
}
PS4_REGISTER_NID("Wl2o5hOVZdw", "sceKernelPrintBacktraceWithModuleInfo", sceKernelPrintBacktraceWithModuleInfo);

// ---- Data exports ----------------------------------------------------------------
/// FreeBSD's `const char *__progname`: the program name, the base name of argv[0], which is
/// what ps4_start passes as argv[0] ("eboot.bin").
PS4_API const char* ps4___progname = "eboot.bin";
PS4_REGISTER_DATA("djxxOmW6-aw", "__progname", ps4___progname);

}  // extern "C"
