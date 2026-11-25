#pragma once
// libkernel — clean-room native replacement (threads, time, memory, files, syscalls, TLS).

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

struct PthreadMutex;      // opaque, libs/libkernel/src/pthread_mutex.cpp
struct PthreadMutexAttr;  // opaque
struct PthreadThread;     // opaque, libs/libkernel/src/pthread.cpp
struct PthreadAttr;
struct PthreadCond;
struct PthreadRwlock;

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libkernel {

// FreeBSD errno values: what PS4 POSIX functions return (host <cerrno> numbers differ).
inline constexpr int32_t kEPERM = 1;
inline constexpr int32_t kEDEADLK = 11;
inline constexpr int32_t kENOMEM = 12;
inline constexpr int32_t kEBUSY = 16;
inline constexpr int32_t kEINVAL = 22;
inline constexpr int32_t kEAGAIN = 35;
inline constexpr int32_t kESRCH = 3;
inline constexpr int32_t kETIMEDOUT = 60;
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

/// How many times the calling thread holds `mutex` (0 if it does not own it).
PS4_API uint32_t mutex_depth_held_by_caller(ScePthreadMutex* mutex);
/// Records the priority protocol (none/inherit/protect); host mutexes do not boost priority.
PS4_API int32_t mutexattr_setprotocol(ScePthreadMutexattr* attr, int32_t protocol);

// sce layer: returns PS4_OK or kSceKernelErrorBase | errno.
PS4_API int32_t scePthreadMutexattrInit(ScePthreadMutexattr* attr);
PS4_API int32_t scePthreadMutexattrSetprotocol(ScePthreadMutexattr* attr, int32_t protocol);
PS4_API int32_t scePthreadMutexTrylock(ScePthreadMutex* mutex);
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

// ---- Threads (src/pthread.cpp) ----
inline constexpr int32_t kThreadDetached = 1;  // SCE_PTHREAD_CREATE_DETACHED (joinable = 0)
inline constexpr int32_t kInheritSched = 4;    // SCE_PTHREAD_INHERIT_SCHED
inline constexpr int32_t kExplicitSched = 0;   // SCE_PTHREAD_EXPLICIT_SCHED
inline constexpr int32_t kSchedFifo = 1;       // FreeBSD SCHED_FIFO / OTHER / RR
inline constexpr int32_t kSchedOther = 2;
inline constexpr int32_t kSchedRr = 3;
inline constexpr int32_t kDefaultThreadPriority = 700;  // the usual PS4 game-thread default
inline constexpr uint64_t kDefaultAffinity = 0x7F;      // the seven cores a title may use
/// Guest frames share the host stack with our native frames: never smaller than this.
inline constexpr uint64_t kMinHostStack = 0x100000;
inline constexpr int32_t kKeysMax = 256;              // SCE_PTHREAD_KEYS_MAX
inline constexpr int32_t kDestructorIterations = 4;   // SCE_PTHREAD_DESTRUCTOR_ITERATIONS

using ScePthread = PthreadThread*;
using ScePthreadAttr = PthreadAttr*;
using ScePthreadCond = PthreadCond*;
using ScePthreadCondattr = void*;    // contents not modelled (clock / process-shared)
using ScePthreadRwlock = PthreadRwlock*;
using ScePthreadRwlockattr = void*;  // contents not modelled
using ScePthreadKey = int32_t;       // 1..kKeysMax; 0 never names a key
/// pthread_once_t: state word first (0 = needs init, 1 = done).
struct ScePthreadOnce {
    int32_t state;
    int32_t reserved;
    void* mutex;
};
struct SceSchedParam {
    int32_t sched_priority;
};
using GuestThreadEntry = void*(PS4_SYSV_ABI*)(void*);
using GuestKeyDestructor = void(PS4_SYSV_ABI*)(void*);
using GuestOnceRoutine = void(PS4_SYSV_ABI*)();

// POSIX layer (FreeBSD errno results). Priority/policy/affinity are recorded, not applied.
PS4_API int32_t pthread_attr_init(ScePthreadAttr* attr);
PS4_API int32_t pthread_attr_destroy(ScePthreadAttr* attr);
PS4_API int32_t pthread_attr_setdetachstate(ScePthreadAttr* attr, int32_t state);
PS4_API int32_t pthread_attr_setstacksize(ScePthreadAttr* attr, uint64_t size);
PS4_API int32_t pthread_attr_setschedparam(ScePthreadAttr* attr, const SceSchedParam* param);
PS4_API int32_t pthread_attr_getschedparam(const ScePthreadAttr* attr, SceSchedParam* param);
PS4_API int32_t pthread_attr_setschedpolicy(ScePthreadAttr* attr, int32_t policy);
PS4_API int32_t pthread_attr_setinheritsched(ScePthreadAttr* attr, int32_t inherit);
PS4_API int32_t pthread_attr_setaffinity(ScePthreadAttr* attr, uint64_t mask);
PS4_API int32_t pthread_attr_getaffinity(const ScePthreadAttr* attr, uint64_t* mask);
/// Fills an initialized attribute object from a running thread.
PS4_API int32_t pthread_attr_get(ScePthread thread, ScePthreadAttr* attr);
/// Starts `entry(arg)` (guest code, System V) on a new host thread.
PS4_API int32_t pthread_create(ScePthread* thread, const ScePthreadAttr* attr, GuestThreadEntry entry, void* arg,
                               const char* name);
PS4_API int32_t pthread_join(ScePthread thread, void** value);
PS4_API int32_t pthread_detach(ScePthread thread);
PS4_API ScePthread pthread_self();
/// Ends the calling guest thread (key destructors run). Throws on the main thread.
PS4_API void pthread_exit(void* value);
PS4_API int32_t pthread_getprio(ScePthread thread, int32_t* priority);
PS4_API int32_t pthread_setprio(ScePthread thread, int32_t priority);
PS4_API int32_t pthread_getaffinity(ScePthread thread, uint64_t* mask);
PS4_API int32_t pthread_setaffinity(ScePthread thread, uint64_t mask);
PS4_API int32_t pthread_cond_init(ScePthreadCond* cond, const ScePthreadCondattr* attr, const char* name);
PS4_API int32_t pthread_cond_destroy(ScePthreadCond* cond);
PS4_API int32_t pthread_cond_signal(ScePthreadCond* cond);
PS4_API int32_t pthread_cond_broadcast(ScePthreadCond* cond);
/// The mutex must be held exactly once by the caller (a recursive depth > 1 throws).
PS4_API int32_t pthread_cond_wait(ScePthreadCond* cond, ScePthreadMutex* mutex);
/// Relative timeout in microseconds (SceKernelUseconds); kETIMEDOUT when it expires.
PS4_API int32_t pthread_cond_timedwait_usec(ScePthreadCond* cond, ScePthreadMutex* mutex, uint32_t usec);
PS4_API int32_t pthread_key_create(ScePthreadKey* key, GuestKeyDestructor destructor);
PS4_API int32_t pthread_key_delete(ScePthreadKey key);
PS4_API void* pthread_getspecific(ScePthreadKey key);
PS4_API int32_t pthread_setspecific(ScePthreadKey key, const void* value);
PS4_API int32_t pthread_once(ScePthreadOnce* once, GuestOnceRoutine routine);
PS4_API int32_t pthread_rwlock_init(ScePthreadRwlock* rw, const ScePthreadRwlockattr* attr, const char* name);
PS4_API int32_t pthread_rwlock_destroy(ScePthreadRwlock* rw);
PS4_API int32_t pthread_rwlock_rdlock(ScePthreadRwlock* rw);
PS4_API int32_t pthread_rwlock_tryrdlock(ScePthreadRwlock* rw);
PS4_API int32_t pthread_rwlock_wrlock(ScePthreadRwlock* rw);
PS4_API int32_t pthread_rwlock_trywrlock(ScePthreadRwlock* rw);
PS4_API int32_t pthread_rwlock_unlock(ScePthreadRwlock* rw);
PS4_API int32_t sched_yield();

// sce layer (kSceKernelErrorBase | errno results).
PS4_API int32_t scePthreadAttrInit(ScePthreadAttr* attr);
PS4_API int32_t scePthreadAttrDestroy(ScePthreadAttr* attr);
PS4_API int32_t scePthreadAttrSetdetachstate(ScePthreadAttr* attr, int32_t state);
PS4_API int32_t scePthreadAttrSetstacksize(ScePthreadAttr* attr, uint64_t size);
PS4_API int32_t scePthreadAttrSetschedparam(ScePthreadAttr* attr, const SceSchedParam* param);
PS4_API int32_t scePthreadAttrGetschedparam(const ScePthreadAttr* attr, SceSchedParam* param);
PS4_API int32_t scePthreadAttrSetschedpolicy(ScePthreadAttr* attr, int32_t policy);
PS4_API int32_t scePthreadAttrSetinheritsched(ScePthreadAttr* attr, int32_t inherit);
PS4_API int32_t scePthreadAttrSetaffinity(ScePthreadAttr* attr, uint64_t mask);
PS4_API int32_t scePthreadAttrGetaffinity(const ScePthreadAttr* attr, uint64_t* mask);
PS4_API int32_t scePthreadAttrGet(ScePthread thread, ScePthreadAttr* attr);
PS4_API int32_t scePthreadCreate(ScePthread* thread, const ScePthreadAttr* attr, GuestThreadEntry entry, void* arg,
                                 const char* name);
PS4_API int32_t scePthreadJoin(ScePthread thread, void** value);
PS4_API int32_t scePthreadDetach(ScePthread thread);
PS4_API ScePthread scePthreadSelf();
PS4_API int32_t scePthreadEqual(ScePthread a, ScePthread b);
PS4_API void scePthreadExit(void* value);
PS4_API void scePthreadYield();
PS4_API int32_t scePthreadGetprio(ScePthread thread, int32_t* priority);
PS4_API int32_t scePthreadSetprio(ScePthread thread, int32_t priority);
PS4_API int32_t scePthreadGetaffinity(ScePthread thread, uint64_t* mask);
PS4_API int32_t scePthreadSetaffinity(ScePthread thread, uint64_t mask);
PS4_API int32_t scePthreadCondInit(ScePthreadCond* cond, const ScePthreadCondattr* attr, const char* name);
PS4_API int32_t scePthreadCondDestroy(ScePthreadCond* cond);
PS4_API int32_t scePthreadCondSignal(ScePthreadCond* cond);
PS4_API int32_t scePthreadCondBroadcast(ScePthreadCond* cond);
PS4_API int32_t scePthreadCondWait(ScePthreadCond* cond, ScePthreadMutex* mutex);
PS4_API int32_t scePthreadCondTimedwait(ScePthreadCond* cond, ScePthreadMutex* mutex, uint32_t usec);
PS4_API int32_t scePthreadKeyCreate(ScePthreadKey* key, GuestKeyDestructor destructor);
PS4_API int32_t scePthreadKeyDelete(ScePthreadKey key);
PS4_API void* scePthreadGetspecific(ScePthreadKey key);
PS4_API int32_t scePthreadSetspecific(ScePthreadKey key, const void* value);
PS4_API int32_t scePthreadOnce(ScePthreadOnce* once, GuestOnceRoutine routine);
PS4_API int32_t scePthreadRwlockInit(ScePthreadRwlock* rw, const ScePthreadRwlockattr* attr, const char* name);
PS4_API int32_t scePthreadRwlockDestroy(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockRdlock(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockTryrdlock(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockWrlock(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockTrywrlock(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockUnlock(ScePthreadRwlock* rw);

// ---- Memory (src/memory.cpp) ----
/// Size of the direct-memory pool (SCE_KERNEL_MAIN_DMEM_SIZE).
inline constexpr uint64_t kDirectMemorySize = 0x180000000ull;
// Protection bits (SCE_KERNEL_PROT_*): CPU = FreeBSD VM_PROT_*, GPU in the high nibble.
inline constexpr int32_t kProtCpuRead = 0x01;
inline constexpr int32_t kProtCpuWrite = 0x02;
inline constexpr int32_t kProtCpuExec = 0x04;
inline constexpr int32_t kProtGpuRead = 0x10;
inline constexpr int32_t kProtGpuWrite = 0x20;
// Map flags (FreeBSD MAP_* plus SCE_KERNEL_MAP_NO_OVERWRITE / NO_COALESCE).
inline constexpr int32_t kMapFlagShared = 0x0001;
inline constexpr int32_t kMapFlagFixed = 0x0010;
inline constexpr int32_t kMapFlagNoOverwrite = 0x0080;
inline constexpr int32_t kMapFlagNoCoalesce = 0x400000;

PS4_API uint64_t sceKernelGetDirectMemorySize();
/// First-fit allocation of `length` bytes of direct memory inside [search_start, search_end)
/// aligned to `alignment` (0 = page). EINVAL for bad arguments, EAGAIN when nothing fits.
PS4_API int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                              size_t alignment, int32_t memory_type,
                                              int64_t* phys_addr_out);
/// Maps allocated direct memory; *address is a hint, or the exact address with kMapFlagFixed.
/// Mapping one physical range twice aliases the same bytes.
PS4_API int32_t sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                         int32_t flags, int64_t direct_memory_start, size_t alignment);
/// Frees whole allocations in [start, start+length) and unmaps their mappings.
PS4_API int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);
/// Private anonymous memory (the C library's heap). The name is advisory.
PS4_API int32_t sceKernelMapNamedFlexibleMemory(void** address, size_t length, int32_t protection,
                                                int32_t flags, const char* name);
/// Unmaps a whole mapping made by the functions above (nothing mapped there: success).
PS4_API int32_t sceKernelMunmap(void* address, size_t length);
PS4_API int32_t sceKernelMprotect(const void* address, size_t length, int32_t protection);
/// Protection range containing `address`: *start = first byte, *end = last byte.
PS4_API int32_t sceKernelQueryMemoryProtection(void* address, void** start, void** end, int32_t* protection);

/// A loud stub kept as the example of PS4_UNIMPLEMENTED (tests rely on it).
PS4_API int32_t sceKernelReportUnpatchedFunctionCall();

/// The executable's process-parameter block (its PT_SCE_PROCPARAM segment, as loaded), which
/// the C library reads its settings from. nullptr if the executable has none.
PS4_API void* sceKernelGetProcParam();

/// _sceKernelRtldSetApplicationHeapAPI: the C library reports the table of its allocator
/// functions (malloc, free, ...: guest code, System V) so that system modules can allocate
/// from the application heap. Our native modules use the host heap, so the table is only
/// recorded; application_heap_api() returns it. Throws on a null table. Returns PS4_OK.
PS4_API int32_t rtld_set_application_heap_api(const void* const* api);
PS4_API const void* const* application_heap_api();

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
PS4_API int32_t PS4_SYSV_ABI sceKernelReportUnpatchedFunctionCall(void);

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetTscFrequency(void);
PS4_API void* PS4_SYSV_ABI sceKernelGetProcParam(void);
PS4_API int32_t PS4_SYSV_ABI ps4__sceKernelRtldSetApplicationHeapAPI(const void* const* api);

/// __stack_chk_guard: the canary that -fstack-protector code compares on function exit.
/// Data export; the guest reads it through its GOT. Set once when libkernel loads.
PS4_API extern uint64_t ps4___stack_chk_guard;

}  // extern "C"

PS4_DECLARE_NID_TABLE(libkernel);
