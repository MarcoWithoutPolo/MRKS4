// libkernel: hand-written functions. Generated stubs live in libkernel_stubs.gen.cpp.

#include "ps4/libkernel.h"

#include <x86intrin.h>

#include <atomic>
#include <chrono>
#include <random>
#include <stdexcept>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;
const Clock::time_point g_process_start = Clock::now();

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libkernel {

int32_t sceKernelUsleep(uint32_t microseconds) {
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    return PS4_OK;
}

uint64_t sceKernelGetProcessTime() {
    const auto elapsed = Clock::now() - g_process_start;
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
}

int32_t sceKernelAllocateDirectMemory(int64_t, int64_t, size_t, size_t, int32_t, int64_t*) {
    PS4_UNIMPLEMENTED("libkernel", "sceKernelAllocateDirectMemory", "rTXw65xmLIA");
}

int32_t sceKernelMapDirectMemory(void**, size_t, int32_t, int32_t, int64_t, size_t) {
    PS4_UNIMPLEMENTED("libkernel", "sceKernelMapDirectMemory", "L-Q3LEjIbgA");
}

uint64_t sceKernelGetTscFrequency() {
    static const uint64_t hz = [] {
        // Best of a few short windows: a preempted sample only ever looks slower.
        uint64_t best = 0;
        for (int i = 0; i < 3; ++i) {
            const auto t0 = Clock::now();
            const uint64_t c0 = __rdtsc();
            while (Clock::now() - t0 < std::chrono::milliseconds(20)) {
            }
            const uint64_t c1 = __rdtsc();
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count();
            const uint64_t estimate = static_cast<uint64_t>(static_cast<double>(c1 - c0) * 1e9 / static_cast<double>(ns));
            if (estimate > best) best = estimate;
        }
        constexpr uint64_t kRound = 1'000'000;  // nominal TSC rates are whole MHz
        return (best + kRound / 2) / kRound * kRound;
    }();
    return hz;
}

namespace {
std::atomic<const void* const*> g_app_heap_api{nullptr};
}  // namespace

int32_t rtld_set_application_heap_api(const void* const* api) {
    if (api == nullptr) throw std::invalid_argument("_sceKernelRtldSetApplicationHeapAPI: null table");
    g_app_heap_api.store(api);
    return PS4_OK;
}

const void* const* application_heap_api() { return g_app_heap_api.load(); }

uint64_t make_stack_guard() {
    std::random_device rd;
    const uint64_t v = (static_cast<uint64_t>(rd()) << 32) ^ rd();
    return v & ~uint64_t{0xFF};
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelUsleep(uint32_t microseconds) {
    return ps4::guest_call<&ps4::libkernel::sceKernelUsleep>("sceKernelUsleep", microseconds);
}
PS4_REGISTER_NID("1jfXLRVzisc", "sceKernelUsleep", sceKernelUsleep);

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetProcessTime(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetProcessTime>("sceKernelGetProcessTime");
}
PS4_REGISTER_NID("4J2sUJmuHZQ", "sceKernelGetProcessTime", sceKernelGetProcessTime);

PS4_API int32_t PS4_SYSV_ABI sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end,
                                                           size_t length, size_t alignment,
                                                           int32_t memory_type, int64_t* phys_addr_out) {
    return ps4::guest_call<&ps4::libkernel::sceKernelAllocateDirectMemory>(
        "sceKernelAllocateDirectMemory", search_start, search_end, length, alignment, memory_type,
        phys_addr_out);
}
PS4_REGISTER_STUB("rTXw65xmLIA", "sceKernelAllocateDirectMemory", sceKernelAllocateDirectMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                                      int32_t flags, int64_t direct_memory_start,
                                                      size_t alignment) {
    return ps4::guest_call<&ps4::libkernel::sceKernelMapDirectMemory>(
        "sceKernelMapDirectMemory", address, length, protection, flags, direct_memory_start, alignment);
}
PS4_REGISTER_STUB("L-Q3LEjIbgA", "sceKernelMapDirectMemory", sceKernelMapDirectMemory);

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetTscFrequency(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetTscFrequency>("sceKernelGetTscFrequency");
}
PS4_REGISTER_NID("1j3S3n-tTW4", "sceKernelGetTscFrequency", sceKernelGetTscFrequency);

PS4_API int32_t PS4_SYSV_ABI ps4__sceKernelRtldSetApplicationHeapAPI(const void* const* api) {
    return ps4::guest_call<&ps4::libkernel::rtld_set_application_heap_api>("_sceKernelRtldSetApplicationHeapAPI",
                                                                           api);
}
PS4_REGISTER_NID("p5EcQeEeJAE", "_sceKernelRtldSetApplicationHeapAPI", ps4__sceKernelRtldSetApplicationHeapAPI);

// ---- Data exports ----------------------------------------------------------------
PS4_API uint64_t ps4___stack_chk_guard = ps4::libkernel::make_stack_guard();
PS4_REGISTER_DATA("f7uOxY9mM1U", "__stack_chk_guard", ps4___stack_chk_guard);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libkernel)
