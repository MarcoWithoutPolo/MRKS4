#pragma once
// libkernel — clean-room native replacement (threads, time, memory, files, syscalls, TLS).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "ps4/common.hpp"

struct PthreadMutex;      // opaque, libs/libkernel/src/pthread_mutex.cpp
struct PthreadMutexAttr;  // opaque
struct PthreadThread;     // opaque, libs/libkernel/src/pthread.cpp
struct PthreadAttr;
struct PthreadCond;
struct PthreadRwlock;
struct PthreadRwlockattr;
struct PthreadCondattr;
struct KernelEqueue;
struct KernelEventFlag;
struct KernelSema;  // opaque, libs/libkernel/src/semaphore.cpp (SceKernelSema)  // opaque, libs/libkernel/src/event_flag.cpp (SceKernelEventFlag)  // opaque, libs/libkernel/src/equeue.cpp (SceKernelEqueue)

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
inline constexpr int32_t kEFAULT = 14;
inline constexpr int32_t kENOENT = 2;
inline constexpr int32_t kEBADF = 9;
inline constexpr int32_t kEACCES = 13;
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
/// A high-resolution counter of time since the process started: time-stamp counter ticks
/// (sceKernelReadTsc) since libkernel loaded. sceKernelGetProcessTimeCounterFrequency gives its
/// ticks per second (the TSC frequency).
PS4_API uint64_t sceKernelGetProcessTimeCounter();
PS4_API uint64_t sceKernelGetProcessTimeCounterFrequency();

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
using ScePthreadCondattr = PthreadCondattr*;  // clock and process-shared setting
inline constexpr int32_t kProcessPrivate = 0, kProcessShared = 1;  // PTHREAD_PROCESS_*
using ScePthreadRwlock = PthreadRwlock*;
using ScePthreadRwlockattr = PthreadRwlockattr*;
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
/// PS4RL_TRACE_THREADS=1: thread creations and starts and mutex destructions are logged.
PS4_API bool trace_threads();
/// The calling thread is about to wait, sleep or yield (or it is ending, or a stub failed it in
/// survey mode). A guest thread's creator waits in pthread_create until the new thread first
/// does one of these (or 100 ms pass): on the console a new thread of higher priority runs at
/// once until it blocks, and titles count on it. Call it before blocking, never after: the
/// creator may hold what the thread waits for. No-op on any other thread or call. Never throws.
PS4_API void thread_may_block() noexcept;
/// Runs the calling thread's C++ thread_local destructors (guest code, System V).
using GuestThreadDtors = void(PS4_SYSV_ABI*)();

/// _sceKernelSetThreadDtors: the C library registers the routine that runs a thread's
/// thread_local destructors. A guest thread that ends (returns from its entry or calls
/// pthread_exit) calls it on its own stack before the pthread key destructors run. nullptr
/// unregisters it. The main thread is not covered: its destructors run from the C library's
/// exit().
PS4_API void set_thread_dtors(GuestThreadDtors dtors);
PS4_API GuestThreadDtors thread_dtors();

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
/// The thread's name (diagnostics; "" if it has none).
PS4_API const char* pthread_name(ScePthread thread);
/// Ends the calling guest thread (key destructors run). Throws on the main thread.
PS4_API void pthread_exit(void* value);
PS4_API int32_t pthread_getprio(ScePthread thread, int32_t* priority);
PS4_API int32_t pthread_setprio(ScePthread thread, int32_t priority);
PS4_API int32_t pthread_getaffinity(ScePthread thread, uint64_t* mask);
PS4_API int32_t pthread_setaffinity(ScePthread thread, uint64_t mask);
/// Condition-variable attributes: the clock a timed wait measures (CLOCK_REALTIME by default;
/// set to it or CLOCK_MONOTONIC, else EINVAL) and the process-shared setting (one process:
/// both values behave alike). EINVAL for a NULL or destroyed attribute.
PS4_API int32_t pthread_condattr_init(ScePthreadCondattr* attr);
PS4_API int32_t pthread_condattr_destroy(ScePthreadCondattr* attr);
PS4_API int32_t pthread_condattr_getclock(const ScePthreadCondattr* attr, int32_t* clock_id);
PS4_API int32_t pthread_condattr_setclock(ScePthreadCondattr* attr, int32_t clock_id);
PS4_API int32_t pthread_condattr_getpshared(const ScePthreadCondattr* attr, int32_t* pshared);
PS4_API int32_t pthread_condattr_setpshared(ScePthreadCondattr* attr, int32_t pshared);
/// `attr` may be NULL (defaults); its clock is kept with the condition variable (cond_clock).
PS4_API int32_t pthread_cond_init(ScePthreadCond* cond, const ScePthreadCondattr* attr, const char* name);
/// The clock a condition variable was created with (tests and diagnostics).
PS4_API int32_t cond_clock(const ScePthreadCond* cond);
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
/// Rwlock attributes record the type (reader/writer preference) a title asks for. It is not
/// applied: the lock is a host shared mutex, which has no preference control. The type value
/// is stored as given (no documented range to validate against).
PS4_API int32_t pthread_rwlockattr_init(ScePthreadRwlockattr* attr);
PS4_API int32_t pthread_rwlockattr_destroy(ScePthreadRwlockattr* attr);
PS4_API int32_t pthread_rwlockattr_settype_np(ScePthreadRwlockattr* attr, int32_t type);
PS4_API int32_t pthread_rwlockattr_gettype_np(const ScePthreadRwlockattr* attr, int32_t* type);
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
PS4_API int32_t scePthreadCondattrInit(ScePthreadCondattr* attr);
PS4_API int32_t scePthreadCondattrDestroy(ScePthreadCondattr* attr);
PS4_API int32_t scePthreadCondattrGetclock(const ScePthreadCondattr* attr, int32_t* clock_id);
PS4_API int32_t scePthreadCondattrSetclock(ScePthreadCondattr* attr, int32_t clock_id);
PS4_API int32_t scePthreadCondattrGetpshared(const ScePthreadCondattr* attr, int32_t* pshared);
PS4_API int32_t scePthreadCondattrSetpshared(ScePthreadCondattr* attr, int32_t pshared);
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
PS4_API int32_t scePthreadRwlockattrInit(ScePthreadRwlockattr* attr);
PS4_API int32_t scePthreadRwlockattrDestroy(ScePthreadRwlockattr* attr);
PS4_API int32_t scePthreadRwlockattrSettype(ScePthreadRwlockattr* attr, int32_t type);
PS4_API int32_t scePthreadRwlockInit(ScePthreadRwlock* rw, const ScePthreadRwlockattr* attr, const char* name);
PS4_API int32_t scePthreadRwlockDestroy(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockRdlock(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockTryrdlock(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockWrlock(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockTrywrlock(ScePthreadRwlock* rw);
PS4_API int32_t scePthreadRwlockUnlock(ScePthreadRwlock* rw);

// ---- Files (src/filesystem.cpp) ----
// Open flags (FreeBSD O_*).
inline constexpr int32_t kOpenReadOnly = 0x0000;
inline constexpr int32_t kOpenWriteOnly = 0x0001;
inline constexpr int32_t kOpenReadWrite = 0x0002;
inline constexpr int32_t kOpenAccessMode = 0x0003;
inline constexpr int32_t kOpenAppend = 0x0008;
inline constexpr int32_t kOpenCreate = 0x0200;
inline constexpr int32_t kOpenTruncate = 0x0400;
inline constexpr int32_t kOpenExclusive = 0x0800;
inline constexpr int32_t kOpenDirectory = 0x20000;
inline constexpr uint16_t kStatModeDir = 0040000;  // S_IFDIR
inline constexpr uint16_t kStatModeReg = 0100000;  // S_IFREG
inline constexpr uint8_t kDirentDir = 4;           // DT_DIR
inline constexpr uint8_t kDirentReg = 8;           // DT_REG

struct KernelTimespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};
/// struct stat as the PS4 (FreeBSD 9, amd64) lays it out: 120 bytes.
struct KernelStat {
    uint32_t st_dev;
    uint32_t st_ino;
    uint16_t st_mode;
    uint16_t st_nlink;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t st_rdev;
    KernelTimespec st_atim;
    KernelTimespec st_mtim;
    KernelTimespec st_ctim;
    int64_t st_size;
    int64_t st_blocks;
    uint32_t st_blksize;
    uint32_t st_flags;
    uint32_t st_gen;
    int32_t st_lspare;
    KernelTimespec st_birthtim;
};
static_assert(sizeof(KernelStat) == 120);
static_assert(offsetof(KernelStat, st_mode) == 8 && offsetof(KernelStat, st_atim) == 24);
static_assert(offsetof(KernelStat, st_size) == 72 && offsetof(KernelStat, st_birthtim) == 104);

/// Maps guest paths "/<name>/..." to `host`/... (`guest_root` is "/<name>").
PS4_API void mount(const std::string& guest_root, const std::filesystem::path& host, bool read_only);
PS4_API void unmount_all();
/// Removes one mount; false when `guest_root` is not mounted.
PS4_API bool unmount(const std::string& guest_root);
/// Host path for a guest path ("." / ".." resolved inside the mount). Throws for unmounted or
/// relative paths.
PS4_API std::filesystem::path translate_path(const char* guest);

/// Returns a descriptor (>= 3) or a negative SCE error. Writes to a read-only mount: EROFS.
PS4_API int32_t sceKernelOpen(const char* path, int32_t flags, uint16_t mode);
PS4_API int32_t sceKernelClose(int32_t fd);
PS4_API int64_t sceKernelRead(int32_t fd, void* buf, uint64_t n);
PS4_API int64_t sceKernelWrite(int32_t fd, const void* buf, uint64_t n);
PS4_API int64_t sceKernelPread(int32_t fd, void* buf, uint64_t n, int64_t offset);
PS4_API int64_t sceKernelPwrite(int32_t fd, const void* buf, uint64_t n, int64_t offset);
PS4_API int64_t sceKernelLseek(int32_t fd, int64_t offset, int32_t whence);
PS4_API int32_t sceKernelFsync(int32_t fd);
PS4_API int32_t sceKernelFtruncate(int32_t fd, int64_t length);
PS4_API int32_t sceKernelFstat(int32_t fd, KernelStat* st);
/// FreeBSD dirent records for a directory descriptor; 0 at the end; *basep = position before.
PS4_API int32_t sceKernelGetdirentries(int32_t fd, char* buf, int32_t nbytes, int64_t* basep);
PS4_API int32_t sceKernelStat(const char* path, KernelStat* st);
PS4_API int32_t sceKernelMkdir(const char* path, uint16_t mode);
PS4_API int32_t sceKernelRmdir(const char* path);
PS4_API int32_t sceKernelUnlink(const char* path);
PS4_API int32_t sceKernelRename(const char* from, const char* to);
PS4_API int32_t sceKernelTruncate(const char* path, int64_t length);
// ---- Signal masks (src/signal.cpp). No signal is ever delivered; each thread keeps a mask. ----
/// FreeBSD sigset_t: 128 bits, signal n is bit n - 1.
struct KernelSigset {
    uint32_t bits[4];
};
static_assert(sizeof(KernelSigset) == 16);
inline constexpr int32_t kSigBlock = 1, kSigUnblock = 2, kSigSetmask = 3;  // FreeBSD SIG_*
inline constexpr int kSigKill = 9, kSigStop = 17;                          // FreeBSD numbers
/// The calling thread's mask: *old = the mask before (if old is not NULL); `set` (if not NULL)
/// is added (kSigBlock), removed (kSigUnblock) or becomes the mask (kSigSetmask). SIGKILL and
/// SIGSTOP stay unblocked. Another `how`: -1 and errno EINVAL. Returns 0.
PS4_API int32_t sigprocmask(int32_t how, const KernelSigset* set, KernelSigset* old);

/// FreeBSD signal handler values: SIG_DFL, SIG_IGN, SIG_ERR; signals are 1..128.
using GuestSignalHandler = void(PS4_SYSV_ABI*)(int32_t);
inline const GuestSignalHandler kSigDfl = nullptr;
inline const GuestSignalHandler kSigIgn = reinterpret_cast<GuestSignalHandler>(std::uintptr_t{1});
inline const GuestSignalHandler kSigErr = reinterpret_cast<GuestSignalHandler>(~std::uintptr_t{0});
inline constexpr int32_t kSigMax = 128;
/// signal(): records `handler` for `signo` and returns the one recorded before (SIG_DFL at
/// first). No signal is ever delivered, so nothing calls it. SIGKILL, SIGSTOP or a number
/// outside 1..128: SIG_ERR and errno EINVAL.
PS4_API GuestSignalHandler signal(int32_t signo, GuestSignalHandler handler);

/// __error(): the calling thread's errno (set by the POSIX-named functions).
PS4_API int32_t* errno_location();
/// _read / _write: as sceKernelRead / Write, but -1 + errno on failure. Descriptors 1 and 2
/// write to the host's stdout / stderr.
PS4_API int64_t posix_read(int32_t fd, void* buf, uint64_t n);
PS4_API int64_t posix_write(int32_t fd, const void* buf, uint64_t n);
/// stat: as sceKernelStat, but -1 + errno on failure.
PS4_API int32_t posix_stat(const char* path, KernelStat* st);

// ---- The process (src/process.cpp) ----
/// _exit(): ends the process at once with `status` (host stdio is flushed, nothing of the
/// guest's; a survey summary is written first). Never returns.
[[noreturn]] PS4_API void posix__exit(int32_t status);
/// __stack_chk_fail(): the title's stack protector found a corrupted frame. Throws (the guest
/// entry turns it into a FATAL abort, which is what the console does: it kills the process).
PS4_API void stack_chk_fail();
/// sceKernelDebugRaiseException(OnReleaseMode)(error code, argument): a title calls them on its
/// fatal-error path. Both throw with the two values, so the run stops there and says so.
PS4_API void sceKernelDebugRaiseException(uint32_t error_code, uint32_t arg);
PS4_API void sceKernelDebugRaiseExceptionOnReleaseMode(uint32_t error_code, uint32_t arg);

/// FreeBSD struct rusage (amd64, 144 bytes).
struct KernelRusage {
    struct Timeval {
        int64_t tv_sec;
        int64_t tv_usec;
    };
    Timeval ru_utime;
    Timeval ru_stime;
    int64_t ru_maxrss;  ///< kilobytes
    int64_t ru_ixrss, ru_idrss, ru_isrss;
    int64_t ru_minflt, ru_majflt, ru_nswap;
    int64_t ru_inblock, ru_oublock;
    int64_t ru_msgsnd, ru_msgrcv;
    int64_t ru_nsignals;
    int64_t ru_nvcsw, ru_nivcsw;
};
static_assert(sizeof(KernelRusage) == 144);
inline constexpr int32_t kRusageSelf = 0, kRusageChildren = -1, kRusageThread = 1;
/// getrusage(): user / system CPU time of the process (kRusageSelf) or the calling thread
/// (kRusageThread), peak resident size in KiB and page faults (process only); all zero for
/// kRusageChildren (a title has no children). Another `who`: -1 + EINVAL; NULL: -1 + EFAULT.
PS4_API int32_t getrusage(int32_t who, KernelRusage* usage);
/// sceKernelMlock(): pages stay resident anyway as far as the title can tell, so this only
/// checks the range: one that wraps around the address space is SCE_KERNEL_ERROR_EINVAL.
PS4_API int32_t sceKernelMlock(const void* addr, uint64_t len);
/// Values in [stack, stack + bytes) (8-byte aligned) that point into the executable's code
/// sections, innermost first, at most max_count: the likely return addresses.
PS4_API std::vector<uint64_t> code_addresses_on_stack(const void* stack, uint64_t bytes, std::size_t max_count);
/// sceKernelPrintBacktraceWithModuleInfo(): prints the calling thread's likely return
/// addresses (code_addresses_on_stack over up to 64 KiB of its stack) to stderr.
PS4_API void sceKernelPrintBacktraceWithModuleInfo();

// ---- Helpers for the title's libc (src/libc_support.cpp) ----
/// Elf64_Phdr (56 bytes).
struct ElfPhdr {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
};
static_assert(sizeof(ElfPhdr) == 56);
inline constexpr uint32_t kPtLoad = 1, kPfX = 1;
/// The leading fields of FreeBSD's struct dl_phdr_info.
struct DlPhdrInfo {
    uint64_t dlpi_addr;  ///< load bias: runtime address = p_vaddr + dlpi_addr
    const char* dlpi_name;
    const ElfPhdr* dlpi_phdr;
    uint16_t dlpi_phnum;
};
/// __elf_phdr_match_addr: 1 if addr lies in an executable PT_LOAD segment of the module, else 0.
PS4_API int32_t elf_phdr_match_addr(const DlPhdrInfo* info, uint64_t addr);
/// __pthread_cxa_finalize: drops the unloading module's fork handlers; none can exist (no
/// pthread_atfork, no fork), so it does nothing.
PS4_API void pthread_cxa_finalize(const DlPhdrInfo* info);
/// _is_signal_return: 0, no frame is a signal trampoline (no signal is ever delivered).
PS4_API int32_t is_signal_return(uint64_t pc);

// ---- Time (src/time.cpp) ----
// FreeBSD clock IDs.
inline constexpr int32_t kClockRealtime = 0;
inline constexpr int32_t kClockVirtual = 1;
inline constexpr int32_t kClockProf = 2;
inline constexpr int32_t kClockMonotonic = 4;
inline constexpr int32_t kClockUptime = 5;
inline constexpr int32_t kClockUptimePrecise = 7;
inline constexpr int32_t kClockUptimeFast = 8;
inline constexpr int32_t kClockRealtimePrecise = 9;
inline constexpr int32_t kClockRealtimeFast = 10;
inline constexpr int32_t kClockMonotonicPrecise = 11;
inline constexpr int32_t kClockMonotonicFast = 12;
inline constexpr int32_t kClockSecond = 13;
inline constexpr int32_t kClockThreadCputime = 14;
inline constexpr int32_t kClockProctime = 15;

struct KernelTimeval {
    int64_t tv_sec;
    int64_t tv_usec;
};
struct KernelTimezone {
    int32_t tz_minuteswest;
    int32_t tz_dsttime;
};

/// Wall-clock IDs: host real time; monotonic/uptime IDs: host steady clock. CPU-time clocks
/// throw (not modelled); unknown IDs: EINVAL.
PS4_API int32_t clock_gettime(int32_t clock_id, KernelTimespec* ts);
PS4_API int32_t sceKernelClockGettime(int32_t clock_id, KernelTimespec* ts);
PS4_API int32_t clock_getres(int32_t clock_id, KernelTimespec* res);
PS4_API int32_t sceKernelClockGetres(int32_t clock_id, KernelTimespec* res);
PS4_API int32_t gettimeofday(KernelTimeval* tv, KernelTimezone* tz);
PS4_API int32_t sceKernelGettimeofday(KernelTimeval* tv);
PS4_API int32_t nanosleep(const KernelTimespec* req, KernelTimespec* rem);
PS4_API int32_t sceKernelNanosleep(const KernelTimespec* req, KernelTimespec* rem);
PS4_API int32_t usleep(uint32_t microseconds);
PS4_API int32_t sceKernelSleep(uint32_t seconds);
/// The time-stamp counter (see sceKernelGetTscFrequency).
PS4_API uint64_t sceKernelReadTsc();

/// The 16-byte zone record the time conversions fill. The C library reads its second half
/// (DST state and offset); the layout is not documented, so it is kept opaque.
struct KernelTimezoneInfo {
    uint8_t bytes[16];
};
/// Local time <-> UTC. A relinked title's console clock is in UTC: no zone offset and no
/// daylight saving (time zones are not modelled), so local time equals UTC, *tz is all zeros
/// and *dst_sec (seconds of DST in effect) is 0. tz and dst_sec may be nullptr; a null result
/// pointer is EINVAL.
PS4_API int32_t sceKernelConvertUtcToLocaltime(int64_t utc, int64_t* local, KernelTimezoneInfo* tz,
                                               int32_t* dst_sec);
/// `is_dst` is the caller's struct tm daylight-saving hint (ignored: there is no DST).
PS4_API int32_t sceKernelConvertLocaltimeToUtc(int64_t local, int32_t is_dst, int64_t* utc,
                                               KernelTimezoneInfo* tz, int32_t* dst_sec);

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
/// sceKernelVirtualQuery flag: an unmapped address reports the next mapping above it.
inline constexpr int32_t kVirtualQueryFindNext = 0x1;

/// SceKernelVirtualQueryInfo (72 bytes).
struct SceKernelVirtualQueryInfo {
    void* start;     // first byte of the range (one protection range of a mapping)
    void* end;       // one past its last byte
    int64_t offset;  // direct memory: physical offset of `start`; flexible: 0
    int32_t protection;
    int32_t memory_type;  // direct memory: the allocation's type; flexible: 0
    uint32_t is_flexible : 1;
    uint32_t is_direct : 1;
    uint32_t is_stack : 1;
    uint32_t is_pooled : 1;
    uint32_t is_committed : 1;
    char name[32];  // the name given to sceKernelMapNamed*Memory, NUL-terminated
};
static_assert(sizeof(SceKernelVirtualQueryInfo) == 72, "SceKernelVirtualQueryInfo layout");

PS4_API uint64_t sceKernelGetDirectMemorySize();
/// First-fit allocation of `length` bytes of direct memory inside [search_start, search_end)
/// aligned to `alignment` (0 = page). EINVAL for bad arguments, EAGAIN when nothing fits.
PS4_API int32_t sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                              size_t alignment, int32_t memory_type,
                                              int64_t* phys_addr_out);
/// Maps allocated direct memory; *address is a hint, or the exact address with kMapFlagFixed.
/// Mapping one physical range twice aliases the same bytes. Physical offsets and fixed addresses
/// that are page (16 KiB) but not 64 KiB aligned, as God of War's PRT pages are, map exactly
/// through Windows placeholder views (Windows 10 1803+; other hosts still need 64 KiB): the
/// 64 KiB hull becomes a placeholder region, carved from a reserved range (whose other parts stay
/// reserved) or taken from free address space, and is released when nothing in it is left.
PS4_API int32_t sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                         int32_t flags, int64_t direct_memory_start, size_t alignment);
/// sceKernelMapDirectMemory with a name for the mapping (may be nullptr); the name labels the
/// range for sceKernelVirtualQuery (up to 31 characters are kept).
PS4_API int32_t sceKernelMapNamedDirectMemory(void** address, size_t length, int32_t protection, int32_t flags,
                                              int64_t direct_memory_start, size_t alignment, const char* name);
/// sceKernelGetPageTableStats: the console's pools of CPU and GPU page-table pages (total and
/// still available). The host maps memory without such a pool, so nothing is ever used and
/// there is no limit: every count is kPageTablePoolUnlimited. EINVAL for a null output.
inline constexpr int32_t kPageTablePoolUnlimited = 0x7FFFFFFF;
PS4_API int32_t sceKernelGetPageTableStats(int32_t* cpu_total, int32_t* cpu_available, int32_t* gpu_total,
                                           int32_t* gpu_available);
/// The memory type of the direct-memory allocation containing physical offset `start`, and that
/// allocation's range [*region_start, *region_end). EINVAL for null outputs; an offset that is
/// not allocated fails loudly (its PS4 error code is not documented).
PS4_API int32_t sceKernelGetDirectMemoryType(int64_t start, int32_t* memory_type, int64_t* region_start,
                                             int64_t* region_end);
/// Frees whole allocations in [start, start+length) and unmaps their mappings.
PS4_API int32_t sceKernelReleaseDirectMemory(int64_t start, size_t length);
/// sceKernelReleaseDirectMemory that first checks every byte of the range is allocated; a gap
/// fails loudly (its PS4 error code is not documented) and nothing is released.
PS4_API int32_t sceKernelCheckedReleaseDirectMemory(int64_t start, size_t length);
/// Private anonymous memory (the C library's heap). The name is kept for sceKernelVirtualQuery.
/// A fixed mapping inside a reserved range is committed in place at 16 KiB granularity; other
/// fixed mappings must be 64 KiB aligned (host granularity).
/// sceKernelMapNamedFlexibleMemory without a name.
PS4_API int32_t sceKernelMapFlexibleMemory(void** address, size_t length, int32_t protection, int32_t flags);
/// Releases flexible memory: sceKernelMunmap for ranges that hold only flexible memory; a range
/// that touches direct memory or a bare reserved range fails loudly.
PS4_API int32_t sceKernelReleaseFlexibleMemory(void* address, size_t length);
PS4_API int32_t sceKernelMapNamedFlexibleMemory(void** address, size_t length, int32_t protection,
                                                int32_t flags, const char* name);
/// Reserves `length` bytes of address space with nothing behind them (inaccessible), for the
/// title to fill with fixed direct or flexible mappings later. *address is a hint (taken when
/// that range of the arena is free, otherwise the lowest free range), or the exact address with
/// kMapFlagFixed (ENOMEM there with kMapFlagNoOverwrite when it is taken). A fixed
/// mapping inside the reserved range takes its part of it. sceKernelMunmap releases a whole
/// reserved piece.
PS4_API int32_t sceKernelReserveVirtualRange(void** address, size_t length, int32_t flags, size_t alignment);
/// Names the mappings and reserved ranges that [address, address+length) touches (31 characters
/// kept), as sceKernelVirtualQuery reports them. A name belongs to a whole mapping, so naming
/// part of one renames all of it. EINVAL for a null name or zero length; a range with nothing
/// mapped or reserved fails loudly (its PS4 error code is not documented).
PS4_API int32_t sceKernelSetVirtualRangeName(const void* address, size_t length, const char* name);
/// Partially-resident-texture apertures: address ranges where the GPU treats pages with nothing
/// mapped as resident zeros instead of faulting (titles reserve the range and map texture
/// tiles into it on demand). libkernel records them; applying them is the GPU library's job
/// (it reads them back with sceKernelGetPrtAperture). Index outside [0, kPrtApertureCount)
/// fails loudly (its PS4 error code is not documented). Initially every aperture is empty.
inline constexpr int32_t kPrtApertureCount = 3;
PS4_API int32_t sceKernelSetPrtAperture(int32_t index, void* address, size_t size);
/// EINVAL for null outputs.
PS4_API int32_t sceKernelGetPrtAperture(int32_t index, void** address, size_t* size);
/// Describes the protection range of a direct or flexible mapping that contains `address` (or,
/// with kVirtualQueryFindNext, the first one above it); a reserved range reports protection 0,
/// not committed. Known are the mappings made by the functions above and the executable's own
/// segments: each section of the running image (bundled modules included, the relinker's
/// ".gap" holes not), committed, with its section's protection and no name. Thread stacks are
/// not reported. EACCES
/// when there is no such range, EINVAL for unknown flags or a null `info`. Copies at most
/// `info_size` bytes of the 72-byte record.
PS4_API int32_t sceKernelVirtualQuery(const void* address, int32_t flags, SceKernelVirtualQueryInfo* info,
                                      size_t info_size);
/// Unmaps every mapping or reserved piece inside [address, address+length); each one it touches
/// must lie inside the range (part of one fails loudly). Nothing mapped there: success.
PS4_API int32_t sceKernelMunmap(void* address, size_t length);
PS4_API int32_t sceKernelMprotect(const void* address, size_t length, int32_t protection);
/// SCE_KERNEL_WB_ONION (0) .. SCE_KERNEL_WB_GARLIC (10): the memory types (CPU/GPU caching).
inline constexpr int32_t kMemoryTypeFirst = 0, kMemoryTypeLast = 10;
/// sceKernelMprotect, then sets the memory type of the range (direct or flexible memory), which
/// sceKernelVirtualQuery reports from then on (splitting its ranges where types change). The
/// type only describes GPU caching, which the host does not have: nothing else changes.
/// God of War's allocator sets types 0 and 3 with CPU+GPU read/write. EINVAL for other types.
PS4_API int32_t sceKernelMtypeprotect(const void* address, size_t length, int32_t memory_type, int32_t protection);

/// SceKernelBatchMapEntry (32 bytes). No reference documents it: layout and the two operations
/// are derived from God of War's PRT streaming, its only user here (src/batch_map.cpp).
struct KernelBatchMapEntry {
    void* start;         ///< virtual address (a fixed mapping, usually inside a reserved range)
    int64_t offset;      ///< map: physical offset of the direct memory
    uint64_t length;
    uint8_t protection;  ///< map only (unmap entries leave it unset)
    uint8_t type;        ///< map only: memory type
    int16_t reserved;
    int32_t operation;   ///< kBatchMapOp*
};
static_assert(sizeof(KernelBatchMapEntry) == 32);
/// Map direct memory at `start` (as a fixed sceKernelMapDirectMemory, then the entry's memory
/// type as sceKernelMtypeprotect), and unmap (sceKernelMunmap).
inline constexpr int32_t kBatchMapOpMapDirect = 0, kBatchMapOpUnmap = 1;
/// Runs `count` entries in order, stopping at the first that fails and returning its result.
/// `processed` (may be NULL: God of War passes NULL) gets how many succeeded. EINVAL for a
/// negative count or NULL entries with count > 0; count 0 succeeds. Other operations throw.
PS4_API int32_t sceKernelBatchMap(const KernelBatchMapEntry* entries, int32_t count, int32_t* processed);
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

/// A title's crash handler (guest code, System V): on the console it runs on its own stack
/// when the process crashes, to add the title's data to the core dump.
using GuestCoredumpHandler = int32_t(PS4_SYSV_ABI*)(void* userdata);
struct CoredumpHandler {
    GuestCoredumpHandler handler = nullptr;
    uint64_t stack_size = 0;
    void* userdata = nullptr;
};
/// sceCoredumpRegisterCoredumpHandler (libSceCoredump, hosted by libkernel): records the
/// handler. A relinked title writes no core dump (a crash ends in "[ps4] FATAL" and abort), so
/// it is not called; coredump_handler() returns what was registered (a later call replaces it).
PS4_API int32_t sceCoredumpRegisterCoredumpHandler(GuestCoredumpHandler handler, uint64_t stack_size, void* userdata);
PS4_API CoredumpHandler coredump_handler();

/// sceKernelGetSanitizerNewReplaceExternal: the table of operator new/delete replacements an
/// AddressSanitizer runtime installs, which the C library adopts when it is not NULL. Relinked
/// titles run without AddressSanitizer, so there is no table: returns nullptr.
PS4_API const void* sceKernelGetSanitizerNewReplaceExternal();
/// sceKernelGetSanitizerMallocReplaceExternal: the same for malloc/free and friends; nullptr.
PS4_API const void* sceKernelGetSanitizerMallocReplaceExternal();
/// sceKernelIsAddressSanitizerEnabled: 0, relinked titles run without AddressSanitizer
/// (1 would make the C library check its mappings against shadow memory).
PS4_API int32_t sceKernelIsAddressSanitizerEnabled();
PS4_API const void* const* application_heap_api();

/// The console a relinked title runs as: a base PS4, not a PS4 Pro ("Neo"). Every PS4 title
/// supports the base console, so it is the compatible choice.
inline constexpr bool kNeoMode = false;
/// 1 in PS4 Pro mode, 0 on a base PS4 (see kNeoMode).
PS4_API int32_t sceKernelIsNeoMode();
/// The console is a PS4, not a PS5 ("Prospero"): the relinked code is the PS4 build.
inline constexpr bool kProspero = false;
/// 1 on a PS5 running the title in backward compatibility, 0 on a PS4 (see kProspero).
PS4_API int32_t sceKernelIsProspero();

/// Ticks per second of the time-stamp counter the guest reads with `rdtsc`. Guest code runs
/// natively, so this is the host CPU's TSC rate, calibrated once against the steady clock.
PS4_API uint64_t sceKernelGetTscFrequency();

/// Loads and starts a module at run time. Relinked titles have their own modules linked in
/// at relink time (ps4-relinker --module) and started before the entry point, so this finds
/// the linked module whose file name (or module name) matches the path's last component and
/// returns its handle (linked module i -> i + 2). A module that was not linked throws with a
/// hint to relink with --module; start arguments, flags, options and a result pointer throw
/// (not modelled: the module already started).
PS4_API int32_t sceKernelLoadStartModule(const char* path, uint64_t argc, const void* argv, uint32_t flags,
                                         const void* opt, int32_t* result);

/// How many thread-exit handlers (__cxa_thread_atexit) the module with this handle still has
/// pending (guest code, System V).
using GuestThreadAtexitCount = int32_t(PS4_SYSV_ABI*)(int32_t module_handle);
/// _sceKernelSetThreadAtexitCount: the C library registers its count routine, which unloading a
/// module consults (a module with pending handlers must stay mapped). Relinked modules are
/// never unloaded, so the routine is recorded for that path; nullptr unregisters it.
/// pending_thread_atexits() asks it, 0 when none is registered.
PS4_API void set_thread_atexit_count(GuestThreadAtexitCount count);
PS4_API int32_t pending_thread_atexits(int32_t module_handle);
/// Prints the module's pending thread-exit handlers (guest code, System V).
using GuestThreadAtexitReport = void(PS4_SYSV_ABI*)(int32_t module_handle);
/// _sceKernelSetThreadAtexitReport: the C library registers its report routine, which an
/// unload that is refused because of pending handlers uses to list them. Recorded like the
/// count routine; report_thread_atexits() calls it (nothing happens when none is registered).
PS4_API void set_thread_atexit_report(GuestThreadAtexitReport report);
PS4_API void report_thread_atexits(int32_t module_handle);
/// A fresh stack-protector canary: 64 random bits with the low byte zeroed, so a string
/// overflow that reaches the canary cannot copy it out (the NUL ends the string first).
PS4_API uint64_t make_stack_guard();
/// SceKernelUuid: FreeBSD's struct uuid (16 bytes).
struct KernelUuid {
    uint32_t time_low;
    uint16_t time_mid;
    uint16_t time_hi_and_version;
    uint8_t clock_seq_hi_and_reserved;
    uint8_t clock_seq_low;
    uint8_t node[6];
};
static_assert(sizeof(KernelUuid) == 16);
/// A new random UUID (RFC 4122 version 4). EFAULT for a NULL pointer (FreeBSD's uuidgen(2)
/// answers EFAULT for an address it cannot store to).
PS4_API int32_t sceKernelUuidCreate(KernelUuid* uuid);
/// The general-purpose input pins (switches a development kit has): none is set, since a
/// relinked title runs as on a retail console, so 0. God of War reads bits 8-15 to pick a
/// debug setting.
PS4_API uint64_t sceKernelGetGPI();

// ---- Event queues (src/equeue.cpp): user events and events native libraries post. ----
inline constexpr int16_t kEvfiltUser = -11;     // EVFILT_USER
inline constexpr int16_t kEvfiltDisplay = -13;  // EVFILT_DISPLAY (video out: flips, vblanks)
inline constexpr int16_t kEvfiltHrTimer = -15;  // EVFILT_HRTIMER

/// SceKernelEvent: FreeBSD's struct kevent (32 bytes).
struct KernelEvent {
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    uint32_t fflags;
    int64_t data;
    void* udata;
};
static_assert(sizeof(KernelEvent) == 32);

/// Creates a queue. Throws for NULL arguments.
PS4_API int32_t sceKernelCreateEqueue(KernelEqueue** eq, const char* name);
/// Deletes a queue; threads waiting on it return EBADF. EBADF for a handle that is not a queue.
PS4_API int32_t sceKernelDeleteEqueue(KernelEqueue* eq);
/// Adds the level-triggered user event `id` (adding it again changes nothing). EBADF.
PS4_API int32_t sceKernelAddUserEvent(KernelEqueue* eq, int32_t id);
/// Triggers user event `id` with `udata`. EBADF; ENOENT for an event that was not added.
PS4_API int32_t sceKernelTriggerUserEvent(KernelEqueue* eq, int32_t id, void* udata);
/// Removes user event `id`. EBADF; ENOENT for an event that was not added.
PS4_API int32_t sceKernelDeleteUserEvent(KernelEqueue* eq, int32_t id);
/// Waits until at least one event is triggered and reports up to `num` of them, in trigger
/// order (user events: ident = id, filter = kEvfiltUser, udata; flags / fflags / data are 0;
/// posted events: their filter, ident, udata and data, see equeue_add_event). Triggered
/// events stay triggered until deleted. `timeout_us` NULL waits forever; on expiry *out = 0
/// and ETIMEDOUT. EBADF for a bad or deleted queue. NULL events / out and num < 1 throw.
PS4_API int32_t sceKernelWaitEqueue(KernelEqueue* eq, KernelEvent* events, int32_t num, int32_t* out,
                                    const uint32_t* timeout_us);
/// Adds high-resolution timer `id` (ident = id, filter kEvfiltHrTimer, `udata`), which fires
/// once, `time` from now; a wait then reports it once with data = 1 (kqueue timers count the
/// expirations since the last report). Adding it again re-arms it with the new time. One-shot
/// is inferred: God of War re-adds its timer (100 us) before every wait and never deletes it.
/// EBADF; EINVAL for a NULL, negative or unnormalised time.
PS4_API int32_t sceKernelAddHRTimerEvent(KernelEqueue* eq, int32_t id, const KernelTimespec* time, void* udata);

/// Events that native libraries post into a title's queue (filters other than EVFILT_USER,
/// e.g. libSceVideoOut's flip events). They are edge-triggered, like kqueue EV_CLEAR: a wait
/// reports a triggered event once, with the data of its last trigger, then clears it.
/// `unreportable`, if not null, marks an event whose ident / data a title would see are not
/// documented: posting it works, but a wait that would report it throws with that text, so
/// a title that waits for it fails loudly instead of receiving made-up values.
/// Results: PS4_OK, sce EBADF for a handle that is not a live queue, sce ENOENT (trigger /
/// delete) for an event that was not added. Adding an existing event replaces its udata.
PS4_API int32_t equeue_add_event(KernelEqueue* eq, int16_t filter, uint64_t ident, void* udata,
                                 const char* unreportable);
PS4_API int32_t equeue_trigger_event(KernelEqueue* eq, int16_t filter, uint64_t ident, int64_t data);
PS4_API int32_t equeue_delete_event(KernelEqueue* eq, int16_t filter, uint64_t ident);

// ---- Asynchronous file I/O (src/aio.cpp) ----
// No reference documents these. Layouts and the completed state are derived from how God of
// War's own I/O batch class calls them (it is the only caller among the titles we run).
// A submission completes before SubmitReadCommands returns, which is a valid order for
// asynchronous I/O: poll and wait then always find it done.

/// SceKernelAioResult: the first 16 bytes of the record a request points at. The library
/// writes only these (titles keep their own data right after).
struct KernelAioResult {
    int64_t return_value;  ///< bytes read, or a negative sce error
    uint32_t state;        ///< kAioStateCompleted once done
    uint32_t reserved;
};
static_assert(sizeof(KernelAioResult) == 16);
/// SceKernelAioRWRequest (40 bytes). `fd` is 4 bytes; titles leave the 4 after it unset.
struct KernelAioRWRequest {
    int64_t offset;
    uint64_t nbyte;
    void* buf;
    KernelAioResult* result;
    int32_t fd;
    uint32_t reserved;
};
static_assert(sizeof(KernelAioRWRequest) == 40);
/// The state God of War waits for (it writes 0 before submitting and compares with 3 only).
inline constexpr uint32_t kAioStateCompleted = 3;

/// Reads `count` requests (each a positioned read, sceKernelPread) and writes a new request id
/// (int32, > 0). Every result gets its return value and kAioStateCompleted before this returns;
/// a failed read is a completed result with a negative return value. `priority` is recorded
/// only: requests run in order. EINVAL for count < 1; NULL pointers throw.
PS4_API int32_t sceKernelAioSubmitReadCommands(KernelAioRWRequest* requests, int32_t count, int32_t priority,
                                               int32_t* id);
/// The state of request `id` (kAioStateCompleted: submissions complete when made). ESRCH for an
/// id that is not live (chosen: titles ignore it); a NULL state throws.
PS4_API int32_t sceKernelAioPollRequest(int32_t id, uint32_t* state);
/// Waits for request `id` (already complete, so `timeout_us` never runs out). ESRCH.
PS4_API int32_t sceKernelAioWaitRequest(int32_t id, uint32_t* state, uint32_t* timeout_us);
/// Cancels request `id`: it has completed, so nothing is cancelled and *state is completed. ESRCH.
PS4_API int32_t sceKernelAioCancelRequest(int32_t id, uint32_t* state);
/// Forgets request `id` (its results stay as written). ESRCH; *state = its last state.
PS4_API int32_t sceKernelAioDeleteRequest(int32_t id, uint32_t* state);

// ---- Event flags (src/event_flag.cpp) ----
// SCE_KERNEL_EVF_ATTR_* and SCE_KERNEL_EVF_WAITMODE_* bits.
inline constexpr uint32_t kEvfAttrThFifo = 0x01, kEvfAttrThPrio = 0x02, kEvfAttrSingle = 0x10, kEvfAttrMulti = 0x20;
inline constexpr uint32_t kEvfWaitAnd = 0x01, kEvfWaitOr = 0x02, kEvfClearAll = 0x10, kEvfClearPat = 0x20;

/// Creates a flag with `init_pattern`. EINVAL for conflicting attribute bits; NULL arguments
/// and option parameters throw.
PS4_API int32_t sceKernelCreateEventFlag(KernelEventFlag** ef, const char* name, uint32_t attr,
                                         uint64_t init_pattern, const void* opt);
/// ESRCH for a handle that is not a flag. Deleting while threads wait throws (not modelled).
PS4_API int32_t sceKernelDeleteEventFlag(KernelEventFlag* ef);
/// ORs `bits` into the pattern and wakes waiters. ESRCH.
PS4_API int32_t sceKernelSetEventFlag(KernelEventFlag* ef, uint64_t bits);
/// ANDs the pattern with `bits` (the bits to keep). ESRCH.
PS4_API int32_t sceKernelClearEventFlag(KernelEventFlag* ef, uint64_t bits);
/// Waits until all (AND) or any (OR) of `pattern` is set; *result gets the pattern at wake-up
/// (before clearing), then CLEAR_ALL / CLEAR_PAT apply. `timeout_us` (NULL: forever) is in/out
/// remaining time; expiry returns ETIMEDOUT. EINVAL for pattern 0 or a bad mode, EPERM for a
/// second waiter on a single-waiter flag, ESRCH.
PS4_API int32_t sceKernelWaitEventFlag(KernelEventFlag* ef, uint64_t pattern, uint32_t mode, uint64_t* result,
                                       uint32_t* timeout_us);
/// Wait without blocking: EBUSY when not satisfied.
PS4_API int32_t sceKernelPollEventFlag(KernelEventFlag* ef, uint64_t pattern, uint32_t mode, uint64_t* result);

// ---- Semaphores (src/semaphore.cpp) ----
inline constexpr uint32_t kSemaAttrThFifo = 0x01, kSemaAttrThPrio = 0x02;  // SCE_KERNEL_SEMA_ATTR_*

/// Creates a semaphore with `init_count` of `max_count` units. EINVAL for counts outside
/// 0 <= init <= max, max >= 1, or unknown attribute bits; NULL arguments and options throw.
PS4_API int32_t sceKernelCreateSema(KernelSema** sem, const char* name, uint32_t attr, int32_t init_count,
                                    int32_t max_count, const void* opt);
/// ESRCH for a handle that is not a semaphore; deleting one with waiters throws (not modelled).
PS4_API int32_t sceKernelDeleteSema(KernelSema* sem);
/// Adds units; EINVAL for a count <= 0 or one that would pass the maximum. ESRCH.
PS4_API int32_t sceKernelSignalSema(KernelSema* sem, int32_t signal_count);
/// Takes `need_count` units, waiting until they are there. `timeout_us` (NULL: forever) is
/// in/out remaining time; expiry returns ETIMEDOUT. EINVAL for need <= 0 or above the maximum.
PS4_API int32_t sceKernelWaitSema(KernelSema* sem, int32_t need_count, uint32_t* timeout_us);
/// Wait without blocking: EBUSY when the units are not there.
PS4_API int32_t sceKernelPollSema(KernelSema* sem, int32_t need_count);

}  // namespace ps4::libkernel

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelUsleep(uint32_t microseconds);
PS4_API uint64_t PS4_SYSV_ABI sceKernelGetProcessTime(void);
PS4_API uint64_t PS4_SYSV_ABI sceKernelGetProcessTimeCounter(void);
PS4_API uint64_t PS4_SYSV_ABI sceKernelGetProcessTimeCounterFrequency(void);
PS4_API int32_t PS4_SYSV_ABI sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end,
                                                           size_t length, size_t alignment,
                                                           int32_t memory_type, int64_t* phys_addr_out);
PS4_API int32_t PS4_SYSV_ABI sceKernelMapDirectMemory(void** address, size_t length, int32_t protection,
                                                      int32_t flags, int64_t direct_memory_start,
                                                      size_t alignment);
PS4_API int32_t PS4_SYSV_ABI sceKernelReportUnpatchedFunctionCall(void);

PS4_API uint64_t PS4_SYSV_ABI sceKernelGetTscFrequency(void);
PS4_API void* PS4_SYSV_ABI sceKernelGetProcParam(void);
PS4_API int32_t PS4_SYSV_ABI sceKernelIsNeoMode(void);
PS4_API int32_t PS4_SYSV_ABI sceKernelIsProspero(void);
PS4_API int32_t PS4_SYSV_ABI ps4__sceKernelRtldSetApplicationHeapAPI(const void* const* api);
PS4_API int32_t PS4_SYSV_ABI sceCoredumpRegisterCoredumpHandler(ps4::libkernel::GuestCoredumpHandler handler,
                                                                uint64_t stack_size, void* userdata);
PS4_API const void* PS4_SYSV_ABI sceKernelGetSanitizerNewReplaceExternal(void);
PS4_API const void* PS4_SYSV_ABI sceKernelGetSanitizerMallocReplaceExternal(void);
PS4_API int32_t PS4_SYSV_ABI sceKernelIsAddressSanitizerEnabled(void);

/// __stack_chk_guard: the canary that -fstack-protector code compares on function exit.
/// Data export; the guest reads it through its GOT. Set once when libkernel loads.
PS4_API extern uint64_t ps4___stack_chk_guard;
/// __progname: the program name ("eboot.bin", the argv[0] ps4_start passes). Data export.
PS4_API extern const char* ps4___progname;

}  // extern "C"

PS4_DECLARE_NID_TABLE(libkernel);
