// libkernel: hand-written functions. Generated stubs live in libkernel_stubs.gen.cpp.

#include "ps4/libkernel.h"

#include <x86intrin.h>

#include <atomic>
#include <mutex>
#include <chrono>
#include <random>
#include <stdexcept>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;
const Clock::time_point g_process_start = Clock::now();
const uint64_t g_process_start_tsc = __rdtsc();

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libkernel {

int32_t sceKernelUsleep(uint32_t microseconds) {
    thread_may_block();
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    return PS4_OK;
}

uint64_t sceKernelGetProcessTime() {
    const auto elapsed = Clock::now() - g_process_start;
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
}

uint64_t sceKernelGetProcessTimeCounter() { return __rdtsc() - g_process_start_tsc; }
uint64_t sceKernelGetProcessTimeCounterFrequency() { return sceKernelGetTscFrequency(); }

int32_t sceKernelReportUnpatchedFunctionCall() {
    PS4_UNIMPLEMENTED("libkernel", "sceKernelReportUnpatchedFunctionCall", "M0z6Dr6TNnM");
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

namespace {
std::mutex g_coredump_lock;
CoredumpHandler g_coredump;
}  // namespace

int32_t sceCoredumpRegisterCoredumpHandler(GuestCoredumpHandler handler, uint64_t stack_size, void* userdata) {
    const std::lock_guard<std::mutex> guard(g_coredump_lock);
    g_coredump = {handler, stack_size, userdata};
    return PS4_OK;
}

CoredumpHandler coredump_handler() {
    const std::lock_guard<std::mutex> guard(g_coredump_lock);
    return g_coredump;
}

const void* sceKernelGetSanitizerNewReplaceExternal() { return nullptr; }  // no AddressSanitizer
const void* sceKernelGetSanitizerMallocReplaceExternal() { return nullptr; }
int32_t sceKernelIsAddressSanitizerEnabled() { return 0; }

int32_t sceKernelIsNeoMode() { return kNeoMode ? 1 : 0; }
int32_t sceKernelIsProspero() { return kProspero ? 1 : 0; }

uint64_t make_stack_guard() {
    std::random_device rd;
    const uint64_t v = (static_cast<uint64_t>(rd()) << 32) ^ rd();
    return v & ~uint64_t{0xFF};
}

uint64_t sceKernelGetGPI() { return 0; }  // retail: no development-kit switches

int32_t sceKernelUuidCreate(KernelUuid* uuid) {
    if (uuid == nullptr) return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(kEFAULT));
    std::random_device rd;
    KernelUuid u{};
    u.time_low = rd();
    const uint32_t mid_hi = rd();
    u.time_mid = static_cast<uint16_t>(mid_hi);
    u.time_hi_and_version = static_cast<uint16_t>(((mid_hi >> 16) & 0x0FFFu) | 0x4000u);  // version 4: random
    const uint32_t seq = rd();
    u.clock_seq_hi_and_reserved = static_cast<uint8_t>(((seq >> 8) & 0x3Fu) | 0x80u);  // RFC 4122 variant
    u.clock_seq_low = static_cast<uint8_t>(seq);
    const uint32_t n0 = rd(), n1 = rd();
    for (int i = 0; i < 4; ++i) u.node[i] = static_cast<uint8_t>(n0 >> (8 * i));
    u.node[4] = static_cast<uint8_t>(n1);
    u.node[5] = static_cast<uint8_t>(n1 >> 8);
    *uuid = u;
    return PS4_OK;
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

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetProcessTimeCounter(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetProcessTimeCounter>("sceKernelGetProcessTimeCounter");
}
PS4_REGISTER_NID("fgxnMeTNUtY", "sceKernelGetProcessTimeCounter", sceKernelGetProcessTimeCounter);

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetProcessTimeCounterFrequency(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetProcessTimeCounterFrequency>(
        "sceKernelGetProcessTimeCounterFrequency");
}
PS4_REGISTER_NID("BNowx2l588E", "sceKernelGetProcessTimeCounterFrequency", sceKernelGetProcessTimeCounterFrequency);

PS4_API int32_t PS4_SYSV_ABI sceKernelReportUnpatchedFunctionCall(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelReportUnpatchedFunctionCall>("sceKernelReportUnpatchedFunctionCall");
}
PS4_REGISTER_STUB("M0z6Dr6TNnM", "sceKernelReportUnpatchedFunctionCall", sceKernelReportUnpatchedFunctionCall);

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetTscFrequency(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetTscFrequency>("sceKernelGetTscFrequency");
}
PS4_REGISTER_NID("1j3S3n-tTW4", "sceKernelGetTscFrequency", sceKernelGetTscFrequency);

PS4_API int32_t PS4_SYSV_ABI ps4__sceKernelRtldSetApplicationHeapAPI(const void* const* api) {
    return ps4::guest_call<&ps4::libkernel::rtld_set_application_heap_api>("_sceKernelRtldSetApplicationHeapAPI",
                                                                           api);
}
PS4_REGISTER_NID("p5EcQeEeJAE", "_sceKernelRtldSetApplicationHeapAPI", ps4__sceKernelRtldSetApplicationHeapAPI);

PS4_API const void* PS4_SYSV_ABI sceKernelGetSanitizerNewReplaceExternal(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetSanitizerNewReplaceExternal>(
        "sceKernelGetSanitizerNewReplaceExternal");
}
PS4_REGISTER_NID("bnZxYgAFeA0", "sceKernelGetSanitizerNewReplaceExternal", sceKernelGetSanitizerNewReplaceExternal);

PS4_API const void* PS4_SYSV_ABI sceKernelGetSanitizerMallocReplaceExternal(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetSanitizerMallocReplaceExternal>(
        "sceKernelGetSanitizerMallocReplaceExternal");
}
PS4_REGISTER_NID("py6L8jiVAN8", "sceKernelGetSanitizerMallocReplaceExternal",
                 sceKernelGetSanitizerMallocReplaceExternal);

PS4_API int32_t PS4_SYSV_ABI sceKernelIsAddressSanitizerEnabled(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelIsAddressSanitizerEnabled>("sceKernelIsAddressSanitizerEnabled");
}
PS4_REGISTER_NID("jh+8XiK4LeE", "sceKernelIsAddressSanitizerEnabled", sceKernelIsAddressSanitizerEnabled);

PS4_API int32_t PS4_SYSV_ABI sceCoredumpRegisterCoredumpHandler(ps4::libkernel::GuestCoredumpHandler handler,
                                                                uint64_t stack_size, void* userdata) {
    return ps4::guest_call<&ps4::libkernel::sceCoredumpRegisterCoredumpHandler>("sceCoredumpRegisterCoredumpHandler",
                                                                                handler, stack_size, userdata);
}
PS4_REGISTER_NID("8zLSfEfW5AU", "sceCoredumpRegisterCoredumpHandler", sceCoredumpRegisterCoredumpHandler);

PS4_API int32_t PS4_SYSV_ABI sceKernelIsNeoMode(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelIsNeoMode>("sceKernelIsNeoMode");
}
PS4_REGISTER_NID("WslcK1FQcGI", "sceKernelIsNeoMode", sceKernelIsNeoMode);

PS4_API int32_t PS4_SYSV_ABI sceKernelUuidCreate(ps4::libkernel::KernelUuid* uuid) {
    return ps4::guest_call<&ps4::libkernel::sceKernelUuidCreate>("sceKernelUuidCreate", uuid);
}
PS4_REGISTER_NID("Xjoosiw+XPI", "sceKernelUuidCreate", sceKernelUuidCreate);

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetGPI(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetGPI>("sceKernelGetGPI");
}
PS4_REGISTER_NID("4oXYe9Xmk0Q", "sceKernelGetGPI", sceKernelGetGPI);

PS4_API int32_t PS4_SYSV_ABI sceKernelIsProspero(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelIsProspero>("sceKernelIsProspero");
}
PS4_REGISTER_NID("mpxAdqW7dKY", "sceKernelIsProspero", sceKernelIsProspero);

// ---- Data exports ----------------------------------------------------------------
PS4_API uint64_t ps4___stack_chk_guard = ps4::libkernel::make_stack_guard();
PS4_REGISTER_DATA("f7uOxY9mM1U", "__stack_chk_guard", ps4___stack_chk_guard);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libkernel)
