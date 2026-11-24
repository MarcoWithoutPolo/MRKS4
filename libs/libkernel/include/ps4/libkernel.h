#pragma once
// libkernel — clean-room native replacement (threads, time, memory, files, syscalls, TLS).

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libkernel {

/// Sleeps the calling thread for at least `microseconds`. Returns PS4_OK.
PS4_API int32_t sceKernelUsleep(uint32_t microseconds);
/// Microseconds elapsed since the process (library) started. Monotonic.
PS4_API uint64_t sceKernelGetProcessTime();

PS4_API int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                              size_t alignment, int32_t memory_type,
                                              int64_t* phys_addr_out);
PS4_API int32_t sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                         int32_t flags, int64_t direct_memory_start, size_t alignment);

}  // namespace ps4::libkernel

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelUsleep(uint32_t microseconds);
PS4_API uint64_t PS4_SYSV_ABI sceKernelGetProcessTime(void);
PS4_API int32_t PS4_SYSV_ABI sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end,
                                                           size_t length, size_t alignment,
                                                           int32_t memory_type, int64_t* phys_addr_out);
PS4_API int32_t PS4_SYSV_ABI sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                                      int32_t flags, int64_t direct_memory_start,
                                                      size_t alignment);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libkernel);
