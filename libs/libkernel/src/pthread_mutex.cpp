// libkernel: pthread mutexes and mutex attributes (scePthreadMutex* and POSIX pthread_mutex*).
//
// Both APIs share one object model. A mutex / attribute is an opaque pointer-sized handle the
// guest stores in its own memory. Two handle values are static initializers that must work
// without an explicit init call: NULL (PTHREAD_MUTEX_INITIALIZER, default type) and 1
// (PTHREAD_ADAPTIVE_MUTEX_INITIALIZER). They are replaced by a real object on first use.
//
// POSIX functions return FreeBSD errno values; sce functions return 0x80020000 | errno.

#include <cstdio>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "ps4/libkernel.h"

struct PthreadMutexAttr {
    int32_t type = ps4::libkernel::kMutexErrorCheck;
    int32_t protocol = ps4::libkernel::kPrioNone;
};

struct PthreadMutex {
    int32_t type = ps4::libkernel::kMutexErrorCheck;
    std::string name;
    std::mutex lock;  // guards owner/count; never held while waiting for the mutex itself
    std::condition_variable released;
    std::thread::id owner;
    uint32_t count = 0;
};

namespace ps4::libkernel {
namespace {

std::mutex& static_init_lock() {
    static std::mutex m;
    return m;
}

PthreadMutex* const kAdaptiveInitializer = reinterpret_cast<PthreadMutex*>(uintptr_t{1});

/// Resolves a handle, creating the object behind a static initializer on first use.
PthreadMutex* resolve(ScePthreadMutex* handle) {
    PthreadMutex* m = *handle;
    if (m != nullptr && m != kAdaptiveInitializer) return m;
    const std::lock_guard<std::mutex> guard(static_init_lock());
    m = *handle;  // another thread may have initialized it meanwhile
    if (m == nullptr || m == kAdaptiveInitializer) {
        auto* fresh = new PthreadMutex;
        fresh->type = m == kAdaptiveInitializer ? kMutexAdaptive : kMutexErrorCheck;
        *handle = fresh;
        m = fresh;
    }
    return m;
}

int32_t sce_error(int32_t err) { return err == 0 ? PS4_OK : static_cast<int32_t>(kSceKernelErrorBase | err); }

bool valid_type(int32_t type) { return type >= kMutexErrorCheck && type <= kMutexAdaptive; }

}  // namespace

// ---- POSIX layer (FreeBSD errno results) --------------------------------------------

int32_t pthread_mutexattr_init(ScePthreadMutexattr* attr) {
    if (attr == nullptr) return kEINVAL;
    *attr = new PthreadMutexAttr;
    return 0;
}

int32_t pthread_mutexattr_destroy(ScePthreadMutexattr* attr) {
    if (attr == nullptr || *attr == nullptr) return kEINVAL;
    delete *attr;
    *attr = nullptr;
    return 0;
}

int32_t pthread_mutexattr_settype(ScePthreadMutexattr* attr, int32_t type) {
    if (attr == nullptr || *attr == nullptr || !valid_type(type)) return kEINVAL;
    (*attr)->type = type;
    return 0;
}

int32_t pthread_mutex_init(ScePthreadMutex* mutex, const ScePthreadMutexattr* attr) {
    return mutex_init(mutex, attr, nullptr);
}

int32_t mutex_init(ScePthreadMutex* mutex, const ScePthreadMutexattr* attr, const char* name) {
    if (mutex == nullptr) return kEINVAL;
    if (attr != nullptr && *attr == nullptr) return kEINVAL;
    auto* m = new PthreadMutex;
    if (attr != nullptr) m->type = (*attr)->type;
    if (name != nullptr) m->name = name;
    *mutex = m;
    return 0;
}

int32_t pthread_mutex_destroy(ScePthreadMutex* mutex) {
    if (mutex == nullptr) return kEINVAL;
    if (trace_threads()) std::fprintf(stderr, "[ps4] mutex at %p destroyed\n", static_cast<void*>(mutex));
    PthreadMutex* m = *mutex;
    if (m == nullptr || m == kAdaptiveInitializer) {  // never used: nothing to free
        *mutex = nullptr;
        return 0;
    }
    {
        const std::lock_guard<std::mutex> guard(m->lock);
        if (m->count != 0) return kEBUSY;
    }
    delete m;
    *mutex = nullptr;
    return 0;
}

int32_t pthread_mutex_lock(ScePthreadMutex* mutex) {
    if (mutex == nullptr) return kEINVAL;
    PthreadMutex* m = resolve(mutex);
    const auto self = std::this_thread::get_id();
    std::unique_lock<std::mutex> lk(m->lock);
    if (m->count != 0 && m->owner == self) {
        if (m->type == kMutexRecursive) {
            ++m->count;
            return 0;
        }
        if (m->type == kMutexNormal) {
            // POSIX: a NORMAL mutex relocked by its owner deadlocks forever. Fail loudly instead.
            throw std::runtime_error("pthread_mutex_lock: NORMAL mutex '" + m->name +
                                     "' relocked by its owner (guaranteed deadlock)");
        }
        return kEDEADLK;  // ERRORCHECK, ADAPTIVE
    }
    if (m->count != 0) thread_may_block();  // before blocking: the creator may hold this mutex
    m->released.wait(lk, [m] { return m->count == 0; });
    m->owner = self;
    m->count = 1;
    return 0;
}

int32_t pthread_mutex_trylock(ScePthreadMutex* mutex) {
    if (mutex == nullptr) return kEINVAL;
    PthreadMutex* m = resolve(mutex);
    const auto self = std::this_thread::get_id();
    const std::lock_guard<std::mutex> guard(m->lock);
    if (m->count != 0) {
        if (m->owner == self && m->type == kMutexRecursive) {
            ++m->count;
            return 0;
        }
        return kEBUSY;
    }
    m->owner = self;
    m->count = 1;
    return 0;
}

int32_t pthread_mutex_unlock(ScePthreadMutex* mutex) {
    if (mutex == nullptr) return kEINVAL;
    PthreadMutex* m = resolve(mutex);
    {
        const std::lock_guard<std::mutex> guard(m->lock);
        if (m->count == 0 || m->owner != std::this_thread::get_id()) return kEPERM;
        if (--m->count != 0) return 0;
        m->owner = std::thread::id();
    }
    m->released.notify_one();
    return 0;
}

uint32_t mutex_depth_held_by_caller(ScePthreadMutex* mutex) {
    if (mutex == nullptr) return 0;
    PthreadMutex* m = resolve(mutex);
    const std::lock_guard<std::mutex> guard(m->lock);
    return m->count != 0 && m->owner == std::this_thread::get_id() ? m->count : 0;
}

int32_t mutexattr_setprotocol(ScePthreadMutexattr* attr, int32_t protocol) {
    if (attr == nullptr || *attr == nullptr || protocol < kPrioNone || protocol > 2) return kEINVAL;
    (*attr)->protocol = protocol;  // recorded; host mutexes do not boost priority
    return 0;
}

// ---- sce layer (0x80020000 | errno results) ------------------------------------------

int32_t scePthreadMutexattrInit(ScePthreadMutexattr* attr) { return sce_error(pthread_mutexattr_init(attr)); }
int32_t scePthreadMutexattrSetprotocol(ScePthreadMutexattr* attr, int32_t protocol) {
    return sce_error(mutexattr_setprotocol(attr, protocol));
}
int32_t scePthreadMutexTrylock(ScePthreadMutex* mutex) { return sce_error(pthread_mutex_trylock(mutex)); }
int32_t scePthreadMutexattrDestroy(ScePthreadMutexattr* attr) {
    return sce_error(pthread_mutexattr_destroy(attr));
}
int32_t scePthreadMutexattrSettype(ScePthreadMutexattr* attr, int32_t type) {
    return sce_error(pthread_mutexattr_settype(attr, type));
}
int32_t scePthreadMutexInit(ScePthreadMutex* mutex, const ScePthreadMutexattr* attr, const char* name) {
    return sce_error(mutex_init(mutex, attr, name));
}
int32_t scePthreadMutexDestroy(ScePthreadMutex* mutex) { return sce_error(pthread_mutex_destroy(mutex)); }
int32_t scePthreadMutexLock(ScePthreadMutex* mutex) { return sce_error(pthread_mutex_lock(mutex)); }
int32_t scePthreadMutexUnlock(ScePthreadMutex* mutex) { return sce_error(pthread_mutex_unlock(mutex)); }

}  // namespace ps4::libkernel

// ---- Guest entry points ----------------------------------------------------------------
namespace k = ps4::libkernel;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexattrInit(k::ScePthreadMutexattr* attr) {
    return ps4::guest_call<&k::scePthreadMutexattrInit>("scePthreadMutexattrInit", attr);
}
PS4_REGISTER_NID("F8bUHwAG284", "scePthreadMutexattrInit", scePthreadMutexattrInit);

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexattrSetprotocol(k::ScePthreadMutexattr* attr, int32_t protocol) {
    return ps4::guest_call<&k::scePthreadMutexattrSetprotocol>("scePthreadMutexattrSetprotocol", attr, protocol);
}
PS4_REGISTER_NID("1FGvU0i9saQ", "scePthreadMutexattrSetprotocol", scePthreadMutexattrSetprotocol);

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexTrylock(k::ScePthreadMutex* mutex) {
    return ps4::guest_call<&k::scePthreadMutexTrylock>("scePthreadMutexTrylock", mutex);
}
PS4_REGISTER_NID("upoVrzMHFeE", "scePthreadMutexTrylock", scePthreadMutexTrylock);

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexattrDestroy(k::ScePthreadMutexattr* attr) {
    return ps4::guest_call<&k::scePthreadMutexattrDestroy>("scePthreadMutexattrDestroy", attr);
}
PS4_REGISTER_NID("smWEktiyyG0", "scePthreadMutexattrDestroy", scePthreadMutexattrDestroy);

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexattrSettype(k::ScePthreadMutexattr* attr, int32_t type) {
    return ps4::guest_call<&k::scePthreadMutexattrSettype>("scePthreadMutexattrSettype", attr, type);
}
PS4_REGISTER_NID("iMp8QpE+XO4", "scePthreadMutexattrSettype", scePthreadMutexattrSettype);

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexInit(k::ScePthreadMutex* mutex, const k::ScePthreadMutexattr* attr,
                                                 const char* name) {
    return ps4::guest_call<&k::scePthreadMutexInit>("scePthreadMutexInit", mutex, attr, name);
}
PS4_REGISTER_NID("cmo1RIYva9o", "scePthreadMutexInit", scePthreadMutexInit);

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexDestroy(k::ScePthreadMutex* mutex) {
    return ps4::guest_call<&k::scePthreadMutexDestroy>("scePthreadMutexDestroy", mutex);
}
PS4_REGISTER_NID("2Of0f+3mhhE", "scePthreadMutexDestroy", scePthreadMutexDestroy);

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexLock(k::ScePthreadMutex* mutex) {
    return ps4::guest_call<&k::scePthreadMutexLock>("scePthreadMutexLock", mutex);
}
PS4_REGISTER_NID("9UK1vLZQft4", "scePthreadMutexLock", scePthreadMutexLock);

PS4_API int32_t PS4_SYSV_ABI scePthreadMutexUnlock(k::ScePthreadMutex* mutex) {
    return ps4::guest_call<&k::scePthreadMutexUnlock>("scePthreadMutexUnlock", mutex);
}
PS4_REGISTER_NID("tn3VlD0hG60", "scePthreadMutexUnlock", scePthreadMutexUnlock);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_mutexattr_init(k::ScePthreadMutexattr* attr) {
    return ps4::guest_call<&k::pthread_mutexattr_init>("pthread_mutexattr_init", attr);
}
PS4_REGISTER_NID("dQHWEsJtoE4", "pthread_mutexattr_init", ps4_pthread_mutexattr_init);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_mutexattr_destroy(k::ScePthreadMutexattr* attr) {
    return ps4::guest_call<&k::pthread_mutexattr_destroy>("pthread_mutexattr_destroy", attr);
}
PS4_REGISTER_NID("HF7lK46xzjY", "pthread_mutexattr_destroy", ps4_pthread_mutexattr_destroy);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_mutexattr_settype(k::ScePthreadMutexattr* attr, int32_t type) {
    return ps4::guest_call<&k::pthread_mutexattr_settype>("pthread_mutexattr_settype", attr, type);
}
PS4_REGISTER_NID("mDmgMOGVUqg", "pthread_mutexattr_settype", ps4_pthread_mutexattr_settype);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_mutex_init(k::ScePthreadMutex* mutex, const k::ScePthreadMutexattr* attr) {
    return ps4::guest_call<&k::pthread_mutex_init>("pthread_mutex_init", mutex, attr);
}
PS4_REGISTER_NID("ttHNfU+qDBU", "pthread_mutex_init", ps4_pthread_mutex_init);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_mutex_destroy(k::ScePthreadMutex* mutex) {
    return ps4::guest_call<&k::pthread_mutex_destroy>("pthread_mutex_destroy", mutex);
}
PS4_REGISTER_NID("ltCfaGr2JGE", "pthread_mutex_destroy", ps4_pthread_mutex_destroy);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_mutex_lock(k::ScePthreadMutex* mutex) {
    return ps4::guest_call<&k::pthread_mutex_lock>("pthread_mutex_lock", mutex);
}
PS4_REGISTER_NID("7H0iTOciTLo", "pthread_mutex_lock", ps4_pthread_mutex_lock);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_mutex_trylock(k::ScePthreadMutex* mutex) {
    return ps4::guest_call<&k::pthread_mutex_trylock>("pthread_mutex_trylock", mutex);
}
PS4_REGISTER_NID("K-jXhbt2gn4", "pthread_mutex_trylock", ps4_pthread_mutex_trylock);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_mutex_unlock(k::ScePthreadMutex* mutex) {
    return ps4::guest_call<&k::pthread_mutex_unlock>("pthread_mutex_unlock", mutex);
}
PS4_REGISTER_NID("2Z+PpY6CaJg", "pthread_mutex_unlock", ps4_pthread_mutex_unlock);

}  // extern "C"
