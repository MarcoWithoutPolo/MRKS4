// libSceGnmDriver: hand-written functions. Generated stubs live in libSceGnmDriver_stubs.gen.cpp.

#include "ps4/libSceGnmDriver.h"

#include <atomic>

#include "draw_shaders.hpp"
#include "shaders.hpp"

// ---- Native implementations -------------------------------------------------
namespace {
std::atomic<uint64_t> g_submit_done_calls{0};
std::atomic<uint64_t> g_validate_calls{0};
}  // namespace

namespace ps4::libSceGnmDriver {

int32_t sceGnmSubmitDone() {
    // The title tells the system it finished submitting for this frame, so the system may
    // suspend the GPU. Nothing here suspends; the call is counted for frame pacing and tests.
    g_submit_done_calls.fetch_add(1, std::memory_order_relaxed);
    return PS4_OK;
}

uint64_t sceGnmGetTheTessellationFactorRingBufferBaseAddress() { return kTessellationFactorRingBase; }

// The GPU's core clock: 800 MHz on the base PS4 (titles scale GPU timestamps by it).
uint64_t sceGnmGetGpuCoreClockFrequency() { return 800000000ull; }

int32_t sceGnmValidateCommandBuffers() {
    // The system's command-buffer validation (a debugging aid) has nothing to add here: the
    // command processor executes every packet itself and fails loudly on any it cannot (gpu.cpp),
    // so a buffer that runs is one it found valid. Counted (validate_calls); its arguments are
    // not read. docs/debt/libSceGnmDriver.md: noop.
    g_validate_calls.fetch_add(1, std::memory_order_relaxed);
    return PS4_OK;
}
uint64_t validate_calls() { return g_validate_calls.load(std::memory_order_relaxed); }

// User performance analysis (the system's GPU profiling mode) is off on a retail console, and
// there is no such mode here.
int32_t sceGnmIsUserPaEnabled() { return 0; }

uint64_t submit_done_calls() { return g_submit_done_calls.load(std::memory_order_relaxed); }

uint64_t shaders_seen() { return ps4::gnm::shaders_seen(); }
uint64_t shaders_replaced() { return ps4::gnm::shaders_replaced(); }
uint64_t fetch_programs_replaced() { return ps4::gnm::draw_shader_stats().fetch_replaced; }
uint64_t draws_with_shaders_ready() { return ps4::gnm::draw_shader_stats().draws_ready; }
uint64_t draws_with_shaders_blocked() { return ps4::gnm::draw_shader_stats().draws_blocked; }

}  // namespace ps4::libSceGnmDriver

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitDone(void) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmSubmitDone>("sceGnmSubmitDone");
}
PS4_REGISTER_NID("yvZ73uQUqrk", "sceGnmSubmitDone", sceGnmSubmitDone);

PS4_API uint64_t PS4_SYSV_ABI sceGnmGetTheTessellationFactorRingBufferBaseAddress(void) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmGetTheTessellationFactorRingBufferBaseAddress>(
        "sceGnmGetTheTessellationFactorRingBufferBaseAddress");
}
PS4_API uint64_t PS4_SYSV_ABI sceGnmGetGpuCoreClockFrequency(void) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmGetGpuCoreClockFrequency>("sceGnmGetGpuCoreClockFrequency");
}
PS4_REGISTER_NID("Fwvh++m9IQI", "sceGnmGetGpuCoreClockFrequency", sceGnmGetGpuCoreClockFrequency);
PS4_REGISTER_NID("ln33zjBrfjk", "sceGnmGetTheTessellationFactorRingBufferBaseAddress",
                 sceGnmGetTheTessellationFactorRingBufferBaseAddress);

PS4_API int32_t PS4_SYSV_ABI sceGnmValidateCommandBuffers(void) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmValidateCommandBuffers>("sceGnmValidateCommandBuffers");
}
PS4_REGISTER_NID("iCO804ZgzdA", "sceGnmValidateCommandBuffers", sceGnmValidateCommandBuffers);

PS4_API int32_t PS4_SYSV_ABI sceGnmIsUserPaEnabled(void) {
    return ps4::guest_call<&ps4::libSceGnmDriver::sceGnmIsUserPaEnabled>("sceGnmIsUserPaEnabled");
}
PS4_REGISTER_NID("jg33rEKLfVs", "sceGnmIsUserPaEnabled", sceGnmIsUserPaEnabled);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceGnmDriver)
