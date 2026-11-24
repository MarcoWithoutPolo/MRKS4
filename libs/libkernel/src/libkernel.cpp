// libkernel: hand-written functions. Generated stubs live in libkernel_stubs.gen.cpp.

#include "ps4/libkernel.h"

#include <chrono>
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
    PS4_UNIMPLEMENTED("libkernel", "sceKernelAllocateDirectMemory", PS4_NID_PENDING);
}

int32_t sceKernelMapDirectMemory(void**, size_t, int32_t, int32_t, int64_t, size_t) {
    PS4_UNIMPLEMENTED("libkernel", "sceKernelMapDirectMemory", PS4_NID_PENDING);
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelUsleep(uint32_t microseconds) {
    return ps4::guest_call<&ps4::libkernel::sceKernelUsleep>("sceKernelUsleep", microseconds);
}
PS4_REGISTER_NID(PS4_NID_PENDING, "sceKernelUsleep", sceKernelUsleep);

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetProcessTime(void) {
    return ps4::guest_call<&ps4::libkernel::sceKernelGetProcessTime>("sceKernelGetProcessTime");
}
PS4_REGISTER_NID(PS4_NID_PENDING, "sceKernelGetProcessTime", sceKernelGetProcessTime);

PS4_API int32_t PS4_SYSV_ABI sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end,
                                                           size_t length, size_t alignment,
                                                           int32_t memory_type, int64_t* phys_addr_out) {
    return ps4::guest_call<&ps4::libkernel::sceKernelAllocateDirectMemory>(
        "sceKernelAllocateDirectMemory", search_start, search_end, length, alignment, memory_type,
        phys_addr_out);
}
PS4_REGISTER_STUB(PS4_NID_PENDING, "sceKernelAllocateDirectMemory", sceKernelAllocateDirectMemory);

PS4_API int32_t PS4_SYSV_ABI sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                                      int32_t flags, int64_t direct_memory_start,
                                                      size_t alignment) {
    return ps4::guest_call<&ps4::libkernel::sceKernelMapDirectMemory>(
        "sceKernelMapDirectMemory", address, length, protection, flags, direct_memory_start, alignment);
}
PS4_REGISTER_STUB(PS4_NID_PENDING, "sceKernelMapDirectMemory", sceKernelMapDirectMemory);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libkernel)
