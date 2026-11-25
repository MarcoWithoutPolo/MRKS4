#pragma once
// libkernel — clean-room native replacement (threads, time, memory, files, syscalls, TLS).

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

struct PthreadMutex;      // opaque, libs/libkernel/src/pthread_mutex.cpp
struct PthreadMutexAttr;  // opaque

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libkernel {

// FreeBSD errno values: what PS4 POSIX functions return (host <cerrno> numbers differ).
inline constexpr int32_t kEPERM = 1;
inline constexpr int32_t kEDEADLK = 11;
inline constexpr int32_t kENOMEM = 12;
inline constexpr int32_t kEBUSY = 16;
inline constexpr int32_t kEINVAL = 22;
/// sce* functions return kSceKernelErrorBase | errno (SCE_KERNEL_ERROR_E*).
inline constexpr uint32_t kSceKernelErrorBase = 0x80020000u;

// Mutex types (SCE_PTHREAD_MUTEX_*) and protocols (SCE_PTHREAD_PRIO_*).
inline constexpr int32_t kMutexErrorCheck = 1;  // also the default type
inline constexpr int32_t kMutexRecursive = 2;
inline constexpr int32_t kMutexNormal = 3;
inline constexpr int32_t kMutexAdaptive = 4;
inline constexpr int32_t kPrioNone = 0;

/// Opaque handles stored in guest memory. NULL and (ScePthreadMutex)1 are the static and
/// adaptive static initializers; both are turned into real mutexes on first use.
using ScePthreadMutex = PthreadMutex*;
using ScePthreadMutexattr = PthreadMutexAttr*;

// POSIX layer: returns 0 or a FreeBSD errno.
PS4_API int32_t pthread_mutexattr_init(ScePthreadMutexattr* attr);
PS4_API int32_t pthread_mutexattr_destroy(ScePthreadMutexattr* attr);
PS4_API int32_t pthread_mutexattr_settype(ScePthreadMutexattr* attr, int32_t type);
PS4_API int32_t pthread_mutex_init(ScePthreadMutex* mutex, const ScePthreadMutexattr* attr);
/// pthread_mutex_init plus a debug name (scePthreadMutexInit). `attr` may be null.
PS4_API int32_t mutex_init(ScePthreadMutex* mutex, const ScePthreadMutexattr* attr, const char* name);
PS4_API int32_t pthread_mutex_destroy(ScePthreadMutex* mutex);
/// Relocking a NORMAL mutex from its owner throws (it would deadlock forever).
PS4_API int32_t pthread_mutex_lock(ScePthreadMutex* mutex);
PS4_API int32_t pthread_mutex_trylock(ScePthreadMutex* mutex);
PS4_API int32_t pthread_mutex_unlock(ScePthreadMutex* mutex);

// sce layer: returns PS4_OK or kSceKernelErrorBase | errno.
PS4_API int32_t scePthreadMutexattrInit(ScePthreadMutexattr* attr);
PS4_API int32_t scePthreadMutexattrDestroy(ScePthreadMutexattr* attr);
PS4_API int32_t scePthreadMutexattrSettype(ScePthreadMutexattr* attr, int32_t type);
PS4_API int32_t scePthreadMutexInit(ScePthreadMutex* mutex, const ScePthreadMutexattr* attr, const char* name);
PS4_API int32_t scePthreadMutexDestroy(ScePthreadMutex* mutex);
PS4_API int32_t scePthreadMutexLock(ScePthreadMutex* mutex);
PS4_API int32_t scePthreadMutexUnlock(ScePthreadMutex* mutex);

/// Sleeps the calling thread for at least `microseconds`. Returns PS4_OK.
PS4_API int32_t sceKernelUsleep(uint32_t microseconds);
/// Microseconds elapsed since the process (library) started. Monotonic.
PS4_API uint64_t sceKernelGetProcessTime();

PS4_API int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                              size_t alignment, int32_t memory_type,
                                              int64_t* phys_addr_out);
PS4_API int32_t sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                         int32_t flags, int64_t direct_memory_start, size_t alignment);

/// Ticks per second of the time-stamp counter the guest reads with `rdtsc`. Guest code runs
/// natively, so this is the host CPU's TSC rate, calibrated once against the steady clock.
PS4_API uint64_t sceKernelGetTscFrequency();

/// A fresh stack-protector canary: 64 random bits with the low byte zeroed, so a string
/// overflow that reaches the canary cannot copy it out (the NUL ends the string first).
PS4_API uint64_t make_stack_guard();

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

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetTscFrequency(void);

/// __stack_chk_guard: the canary that -fstack-protector code compares on function exit.
/// Data export; the guest reads it through its GOT. Set once when libkernel loads.
PS4_API extern uint64_t ps4___stack_chk_guard;

}  // extern "C"

PS4_DECLARE_NID_TABLE(libkernel);
