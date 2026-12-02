// libkernel: threads and thread synchronization other than mutexes (pthread_mutex.cpp).
//
//  * A guest thread is a host thread that calls the guest entry point with the System V ABI.
//    Its guest TLS block / thread pointer is created on first use (runtime.cpp), as for the
//    main thread. The host stack is at least kMinHostStack: guest frames share it with our
//    native library frames.
//  * Priority, scheduling policy and CPU affinity are recorded and reported back, but not
//    applied to host scheduling: PS4 priority numbers and core masks have no faithful
//    Windows/Linux equivalent (titles that depend on strict priorities may behave differently).
//  * Handles are opaque pointers stored in guest memory, like mutexes. Condition variables
//    and rwlocks accept the NULL static initializer.
//
// POSIX functions return FreeBSD errno values; sce functions return 0x80020000 | errno.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>

#include "ps4/libkernel.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <process.h>
#  include <windows.h>
#else
#  include <pthread.h>
#endif

namespace k = ps4::libkernel;

struct PthreadAttr {
    int32_t detach_state = 0;  // joinable
    int32_t inherit_sched = k::kInheritSched;
    int32_t policy = k::kSchedFifo;
    int32_t priority = k::kDefaultThreadPriority;
    uint64_t stack_size = k::kMinHostStack;
    uint64_t affinity = k::kDefaultAffinity;
};

struct PthreadThread {
    std::mutex lock;
    std::condition_variable done;
    k::GuestThreadEntry entry = nullptr;
    void* arg = nullptr;
    void* result = nullptr;
    bool finished = false;
    bool detached = false;
    bool joined = false;
    bool guest_created = false;  // false: the main thread or a host thread we adopted
    std::string name;
    int32_t priority = k::kDefaultThreadPriority;
    int32_t policy = k::kSchedFifo;
    uint64_t affinity = k::kDefaultAffinity;
    uint64_t stack_size = 0;
    // Set when the thread starts running (shared: a detached thread may be gone before its
    // creator looks).
    std::shared_ptr<std::atomic<bool>> started;
#if defined(_WIN32)
    HANDLE handle = nullptr;
#else
    pthread_t handle{};
#endif
};

struct PthreadCond {
    std::mutex lock;
    std::condition_variable cv;
    uint64_t generation = 0;
    uint32_t waiters = 0;
    std::string name;
    int32_t clock = 0;  // CLOCK_REALTIME, or the attribute's clock
};

struct PthreadCondattr {
    int32_t clock = 0;    // CLOCK_REALTIME
    int32_t pshared = 0;  // PTHREAD_PROCESS_PRIVATE
};

struct PthreadRwlockattr {
    int32_t type = 0;  // recorded only (see pthread_rwlockattr_settype_np)
};

struct PthreadRwlock {
    std::shared_mutex lock;
    std::mutex state;  // guards writer
    std::thread::id writer;
    std::string name;
};

namespace ps4::libkernel {
namespace {

int32_t sce_error(int32_t err) { return err == 0 ? PS4_OK : static_cast<int32_t>(kSceKernelErrorBase | err); }

// ---- current thread ----------------------------------------------------------------------
thread_local PthreadThread* t_current = nullptr;
thread_local std::unique_ptr<PthreadThread> t_adopted;  // main thread / foreign host threads
// A new guest thread's creator waits on this flag (wait_started) until the thread first
// blocks: k::thread_may_block() sets it once and forgets it. The thread object owns the flag
// until the thread ends, so the pointer stays valid as long as it is set.
thread_local std::atomic<bool>* t_start_gate = nullptr;

PthreadThread* current() {
    if (t_current == nullptr) {
        t_adopted = std::make_unique<PthreadThread>();
        t_adopted->name = "main";
        t_current = t_adopted.get();
    }
    return t_current;
}

// ---- keys ---------------------------------------------------------------------------------
struct KeySlot {
    bool used = false;
    GuestKeyDestructor destructor = nullptr;
};

std::mutex& keys_lock() {
    static std::mutex m;
    return m;
}
KeySlot* key_slots() {
    static KeySlot slots[kKeysMax + 1];  // index = key (1-based)
    return slots;
}
thread_local std::unordered_map<int32_t, void*> t_specific;

bool valid_key(ScePthreadKey key) {
    if (key < 1 || key > kKeysMax) return false;
    const std::lock_guard<std::mutex> guard(keys_lock());
    return key_slots()[key].used;
}

/// Runs key destructors for the exiting guest thread (up to kDestructorIterations passes).
void run_key_destructors() {
    for (int pass = 0; pass < kDestructorIterations; ++pass) {
        bool any = false;
        for (auto& [key, value] : t_specific) {
            if (value == nullptr) continue;
            GuestKeyDestructor dtor = nullptr;
            {
                const std::lock_guard<std::mutex> guard(keys_lock());
                if (key_slots()[key].used) dtor = key_slots()[key].destructor;
            }
            void* v = value;
            value = nullptr;
            if (dtor != nullptr) {
                dtor(v);
                any = true;
            }
        }
        if (!any) break;
    }
}

// ---- thread lifetime ------------------------------------------------------------------------
std::atomic<GuestThreadDtors> g_thread_dtors{nullptr};  // _sceKernelSetThreadDtors

void close_handle(PthreadThread* t) {
#if defined(_WIN32)
    if (t->handle != nullptr) CloseHandle(t->handle);
    t->handle = nullptr;
#else
    (void)t;
#endif
}

/// Records the result and releases the thread object if nobody will join it.
void finish(PthreadThread* t, void* result) {
    if (const GuestThreadDtors dtors = g_thread_dtors.load()) dtors();  // thread_local objects first
    run_key_destructors();
    bool free_now = false;
    {
        const std::lock_guard<std::mutex> guard(t->lock);
        t->result = result;
        t->finished = true;
        free_now = t->detached;
    }
    t->done.notify_all();
    if (free_now) {
        close_handle(t);
        delete t;
    }
    t_current = nullptr;
}

#if defined(_WIN32)
unsigned __stdcall thread_main(void* p) {
#else
void* thread_main(void* p) {
#endif
    auto* t = static_cast<PthreadThread*>(p);
    t_current = t;
    t_start_gate = t->started.get();  // opened by k::thread_may_block()
    if (k::trace_threads()) {
        std::fprintf(stderr, "[ps4] thread '%s' starts (entry %p, arg %p)\n", t->name.c_str(), reinterpret_cast<void*>(t->entry), t->arg);
    }
    void* result = t->entry(t->arg);  // guest code, System V
    k::thread_may_block();  // a thread that never blocked releases its creator as it ends
    finish(t, result);
    return 0;
}

// scePthreadCreate returns once the new thread first waits, sleeps, yields or ends (at most
// 100 ms, then it goes on). On the console a new thread starts at once (seven cores, most idle)
// and one of higher priority runs until it blocks, and titles count on it:
//  * Bloodborne's movie object waits for its audio thread only if that thread has marked itself
//    running, so skipping the opening movie the moment it starts freed the object under a thread
//    the host had not scheduled yet ("Mutex is not initialized").
//  * God of War's first static constructor creates its 'Async MemMapping Worker' on a static
//    object whose own constructor, some twenty constructors later, zeroes it: the worker must
//    have read its entry and argument by then. Waiting only until the thread had started lost
//    that race whenever anything slowed the new thread (a debugger, PS4RL_TRACE_THREADS).
void wait_started(const std::atomic<bool>& started) {
    // Waiting for a child is a wait too: a new thread that creates threads of its own releases
    // its own creator first, so the 100 ms caps do not add up down a chain of creations.
    k::thread_may_block();
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (!started.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() > give_up) return;
        std::this_thread::yield();
    }
}

PthreadAttr* attr_of(const ScePthreadAttr* attr) {
    return attr != nullptr && *attr != nullptr ? *attr : nullptr;
}

}  // namespace

bool trace_threads() {
    static const bool on = [] {
        const char* v = std::getenv("PS4RL_TRACE_THREADS");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    return on;
}

void thread_may_block() noexcept {
    if (std::atomic<bool>* gate = t_start_gate) {
        t_start_gate = nullptr;
        gate->store(true, std::memory_order_release);
    }
}

// ---- attributes ------------------------------------------------------------------------------
int32_t pthread_attr_init(ScePthreadAttr* attr) {
    if (attr == nullptr) return kEINVAL;
    *attr = new PthreadAttr;
    return 0;
}
int32_t pthread_attr_destroy(ScePthreadAttr* attr) {
    if (attr_of(attr) == nullptr) return kEINVAL;
    delete *attr;
    *attr = nullptr;
    return 0;
}
int32_t pthread_attr_setdetachstate(ScePthreadAttr* attr, int32_t state) {
    if (attr_of(attr) == nullptr || (state != 0 && state != kThreadDetached)) return kEINVAL;
    (*attr)->detach_state = state;
    return 0;
}
int32_t pthread_attr_setstacksize(ScePthreadAttr* attr, uint64_t size) {
    if (attr_of(attr) == nullptr || size == 0) return kEINVAL;
    (*attr)->stack_size = size;
    return 0;
}
int32_t pthread_attr_setschedparam(ScePthreadAttr* attr, const SceSchedParam* param) {
    if (attr_of(attr) == nullptr || param == nullptr) return kEINVAL;
    (*attr)->priority = param->sched_priority;
    return 0;
}
int32_t pthread_attr_getschedparam(const ScePthreadAttr* attr, SceSchedParam* param) {
    if (attr_of(attr) == nullptr || param == nullptr) return kEINVAL;
    param->sched_priority = (*attr)->priority;
    return 0;
}
int32_t pthread_attr_setschedpolicy(ScePthreadAttr* attr, int32_t policy) {
    if (attr_of(attr) == nullptr || policy < kSchedFifo || policy > kSchedRr) return kEINVAL;
    (*attr)->policy = policy;
    return 0;
}
int32_t pthread_attr_setinheritsched(ScePthreadAttr* attr, int32_t inherit) {
    if (attr_of(attr) == nullptr || (inherit != kInheritSched && inherit != kExplicitSched)) return kEINVAL;
    (*attr)->inherit_sched = inherit;
    return 0;
}
int32_t pthread_attr_setaffinity(ScePthreadAttr* attr, uint64_t mask) {
    if (attr_of(attr) == nullptr || mask == 0) return kEINVAL;
    (*attr)->affinity = mask;
    return 0;
}
int32_t pthread_attr_getaffinity(const ScePthreadAttr* attr, uint64_t* mask) {
    if (attr_of(attr) == nullptr || mask == nullptr) return kEINVAL;
    *mask = (*attr)->affinity;
    return 0;
}
int32_t pthread_attr_get(ScePthread thread, ScePthreadAttr* attr) {
    if (thread == nullptr || attr_of(attr) == nullptr) return kEINVAL;
    PthreadAttr& a = **attr;
    const std::lock_guard<std::mutex> guard(thread->lock);
    a.detach_state = thread->detached ? kThreadDetached : 0;
    a.priority = thread->priority;
    a.policy = thread->policy;
    a.affinity = thread->affinity;
    a.inherit_sched = kExplicitSched;
    if (thread->stack_size != 0) a.stack_size = thread->stack_size;
    return 0;
}

// ---- threads ---------------------------------------------------------------------------------
int32_t pthread_create(ScePthread* thread, const ScePthreadAttr* attr, GuestThreadEntry entry, void* arg,
                       const char* name) {
    if (thread == nullptr || entry == nullptr || (attr != nullptr && *attr == nullptr)) return kEINVAL;
    PthreadThread* self = current();
    auto t = std::make_unique<PthreadThread>();
    t->entry = entry;
    t->arg = arg;
    t->guest_created = true;
    t->name = name != nullptr ? name : "";
    const PthreadAttr defaults;
    const PthreadAttr& a = attr_of(attr) != nullptr ? **attr : defaults;
    t->detached = a.detach_state == kThreadDetached;
    t->stack_size = std::max<uint64_t>(a.stack_size, kMinHostStack);
    t->affinity = a.affinity;
    {
        const std::lock_guard<std::mutex> guard(self->lock);
        t->priority = a.inherit_sched == kInheritSched ? self->priority : a.priority;
        t->policy = a.inherit_sched == kInheritSched ? self->policy : a.policy;
    }
    PthreadThread* raw = t.get();
    *thread = raw;  // visible before the thread runs, as titles expect
    if (k::trace_threads()) {
        std::fprintf(stderr, "[ps4] thread '%s' created by '%s' (entry %p, arg %p, priority %d, affinity 0x%llx)\n", raw->name.c_str(),
                     self->name.c_str(), reinterpret_cast<void*>(entry), arg, raw->priority, static_cast<unsigned long long>(raw->affinity));
    }
#if defined(_WIN32)
    // Suspended until the handle is stored, so a fast detached thread cannot free itself first.
    // The stack size is the commit size: the whole stack is committed up front, because PS4
    // code allocates big frames with a plain `sub rsp` and no stack probes, and Windows only
    // grows a stack one guard page at a time (God of War's main loop takes 80 KiB at once).
    const uintptr_t h = _beginthreadex(nullptr, static_cast<unsigned>(t->stack_size), &thread_main, raw,
                                       CREATE_SUSPENDED, nullptr);
    if (h == 0) {
        *thread = nullptr;
        return kEAGAIN;
    }
    raw->handle = reinterpret_cast<HANDLE>(h);
    const std::shared_ptr<std::atomic<bool>> started = raw->started = std::make_shared<std::atomic<bool>>(false);
    t.release();
    ResumeThread(raw->handle);
    wait_started(*started);
#else
    pthread_attr_t pa;
    ::pthread_attr_init(&pa);
    ::pthread_attr_setstacksize(&pa, static_cast<size_t>(t->stack_size));
    ::pthread_attr_setdetachstate(&pa, PTHREAD_CREATE_DETACHED);  // lifetime is ours
    const std::shared_ptr<std::atomic<bool>> started = raw->started = std::make_shared<std::atomic<bool>>(false);
    const int rc = ::pthread_create(&raw->handle, &pa, &thread_main, raw);
    ::pthread_attr_destroy(&pa);
    if (rc != 0) {
        *thread = nullptr;
        return kEAGAIN;
    }
    t.release();
    wait_started(*started);
#endif
    return 0;
}

int32_t pthread_join(ScePthread thread, void** value) {
    if (thread == nullptr) return kEINVAL;
    if (thread == current()) return kEDEADLK;
    {
        std::unique_lock<std::mutex> lk(thread->lock);
        if (thread->detached || thread->joined || !thread->guest_created) return kEINVAL;
        thread->joined = true;
        if (!thread->finished) thread_may_block();
        thread->done.wait(lk, [thread] { return thread->finished; });
        if (value != nullptr) *value = thread->result;
    }
#if defined(_WIN32)
    if (thread->handle != nullptr) WaitForSingleObject(thread->handle, INFINITE);  // host thread fully gone
#endif
    close_handle(thread);
    delete thread;
    return 0;
}

int32_t pthread_detach(ScePthread thread) {
    if (thread == nullptr) return kEINVAL;
    bool free_now = false;
    {
        const std::lock_guard<std::mutex> guard(thread->lock);
        if (thread->detached || thread->joined) return kEINVAL;
        thread->detached = true;
        free_now = thread->finished && thread->guest_created;
    }
    if (free_now) {
        close_handle(thread);
        delete thread;
    }
    return 0;
}

ScePthread pthread_self() { return current(); }
const char* pthread_name(ScePthread thread) { return thread != nullptr ? thread->name.c_str() : ""; }

void set_thread_dtors(GuestThreadDtors dtors) { g_thread_dtors.store(dtors); }
GuestThreadDtors thread_dtors() { return g_thread_dtors.load(); }

void pthread_exit(void* value) {
    PthreadThread* t = current();
    if (!t->guest_created) {
        throw std::runtime_error("scePthreadExit on the main thread is not supported yet");
    }
    thread_may_block();  // ending without having blocked releases the creator
    finish(t, value);
#if defined(_WIN32)
    _endthreadex(0);
#else
    ::pthread_exit(nullptr);  // NOTE: forced unwinding through guest frames is untested
#endif
}

int32_t pthread_getprio(ScePthread thread, int32_t* priority) {
    if (thread == nullptr || priority == nullptr) return kEINVAL;
    const std::lock_guard<std::mutex> guard(thread->lock);
    *priority = thread->priority;
    return 0;
}
int32_t pthread_setprio(ScePthread thread, int32_t priority) {
    if (thread == nullptr) return kEINVAL;
    const std::lock_guard<std::mutex> guard(thread->lock);
    thread->priority = priority;  // recorded, not applied to host scheduling
    return 0;
}
int32_t pthread_getaffinity(ScePthread thread, uint64_t* mask) {
    if (thread == nullptr || mask == nullptr) return kEINVAL;
    const std::lock_guard<std::mutex> guard(thread->lock);
    *mask = thread->affinity;
    return 0;
}
int32_t pthread_setaffinity(ScePthread thread, uint64_t mask) {
    if (thread == nullptr || mask == 0) return kEINVAL;
    const std::lock_guard<std::mutex> guard(thread->lock);
    thread->affinity = mask;  // recorded, not applied to host scheduling
    return 0;
}

// ---- condition variables -----------------------------------------------------------------------
namespace {
std::mutex& static_init_lock() {
    static std::mutex m;
    return m;
}
template <typename T>
T* resolve_static(T** handle) {
    if (*handle != nullptr) return *handle;
    const std::lock_guard<std::mutex> guard(static_init_lock());
    if (*handle == nullptr) *handle = new T;
    return *handle;
}

int32_t cond_wait_for(ScePthreadCond* cond, ScePthreadMutex* mutex, const std::chrono::microseconds* timeout) {
    if (cond == nullptr || mutex == nullptr) return kEINVAL;
    const uint32_t depth = mutex_depth_held_by_caller(mutex);
    if (depth == 0) return kEPERM;
    if (depth > 1) {
        throw std::runtime_error("condition wait with a recursively locked mutex (depth " + std::to_string(depth) +
                                 ") is not supported");
    }
    PthreadCond* c = resolve_static(cond);
    bool timed_out = false;
    {
        std::unique_lock<std::mutex> lk(c->lock);
        const uint64_t generation = c->generation;
        ++c->waiters;
        thread_may_block();
        pthread_mutex_unlock(mutex);  // after taking c->lock: no wakeup can be lost
        auto woken = [c, generation] { return c->generation != generation; };
        if (timeout != nullptr) {
            timed_out = !c->cv.wait_for(lk, *timeout, woken);
        } else {
            c->cv.wait(lk, woken);
        }
        --c->waiters;
    }
    pthread_mutex_lock(mutex);
    return timed_out ? kETIMEDOUT : 0;
}
}  // namespace

int32_t pthread_condattr_init(ScePthreadCondattr* attr) {
    if (attr == nullptr) return kEINVAL;
    *attr = new PthreadCondattr;
    return 0;
}
int32_t pthread_condattr_destroy(ScePthreadCondattr* attr) {
    if (attr == nullptr || *attr == nullptr) return kEINVAL;
    delete *attr;
    *attr = nullptr;
    return 0;
}
int32_t pthread_condattr_getclock(const ScePthreadCondattr* attr, int32_t* clock_id) {
    if (attr == nullptr || *attr == nullptr || clock_id == nullptr) return kEINVAL;
    *clock_id = (*attr)->clock;
    return 0;
}
int32_t pthread_condattr_setclock(ScePthreadCondattr* attr, int32_t clock_id) {
    if (attr == nullptr || *attr == nullptr) return kEINVAL;
    if (clock_id != kClockRealtime && clock_id != kClockMonotonic) return kEINVAL;
    (*attr)->clock = clock_id;
    return 0;
}
int32_t pthread_condattr_getpshared(const ScePthreadCondattr* attr, int32_t* pshared) {
    if (attr == nullptr || *attr == nullptr || pshared == nullptr) return kEINVAL;
    *pshared = (*attr)->pshared;
    return 0;
}
int32_t pthread_condattr_setpshared(ScePthreadCondattr* attr, int32_t pshared) {
    if (attr == nullptr || *attr == nullptr) return kEINVAL;
    if (pshared != kProcessPrivate && pshared != kProcessShared) return kEINVAL;
    (*attr)->pshared = pshared;
    return 0;
}

int32_t pthread_cond_init(ScePthreadCond* cond, const ScePthreadCondattr* attr, const char* name) {
    if (cond == nullptr) return kEINVAL;
    if (attr != nullptr && *attr == nullptr) return kEINVAL;  // a destroyed attribute
    auto* c = new PthreadCond;
    if (name != nullptr) c->name = name;
    if (attr != nullptr) c->clock = (*attr)->clock;
    *cond = c;
    return 0;
}
int32_t cond_clock(const ScePthreadCond* cond) {
    if (cond == nullptr || *cond == nullptr) throw std::invalid_argument("cond_clock: no condition variable");
    return (*cond)->clock;
}
int32_t pthread_cond_destroy(ScePthreadCond* cond) {
    if (cond == nullptr) return kEINVAL;
    if (*cond == nullptr) return 0;
    {
        const std::lock_guard<std::mutex> guard((*cond)->lock);
        if ((*cond)->waiters != 0) return kEBUSY;
    }
    delete *cond;
    *cond = nullptr;
    return 0;
}
int32_t pthread_cond_signal(ScePthreadCond* cond) {
    if (cond == nullptr) return kEINVAL;
    PthreadCond* c = resolve_static(cond);
    {
        const std::lock_guard<std::mutex> guard(c->lock);
        if (c->waiters == 0) return 0;
        ++c->generation;
    }
    c->cv.notify_one();
    return 0;
}
int32_t pthread_cond_broadcast(ScePthreadCond* cond) {
    if (cond == nullptr) return kEINVAL;
    PthreadCond* c = resolve_static(cond);
    {
        const std::lock_guard<std::mutex> guard(c->lock);
        if (c->waiters == 0) return 0;
        ++c->generation;
    }
    c->cv.notify_all();
    return 0;
}
int32_t pthread_cond_wait(ScePthreadCond* cond, ScePthreadMutex* mutex) { return cond_wait_for(cond, mutex, nullptr); }
int32_t pthread_cond_timedwait_usec(ScePthreadCond* cond, ScePthreadMutex* mutex, uint32_t usec) {
    const std::chrono::microseconds timeout(usec);
    return cond_wait_for(cond, mutex, &timeout);
}

// ---- thread-specific data ----------------------------------------------------------------------
int32_t pthread_key_create(ScePthreadKey* key, GuestKeyDestructor destructor) {
    if (key == nullptr) return kEINVAL;
    const std::lock_guard<std::mutex> guard(keys_lock());
    for (int32_t i = 1; i <= kKeysMax; ++i) {
        if (!key_slots()[i].used) {
            key_slots()[i] = {true, destructor};
            *key = i;
            return 0;
        }
    }
    return kEAGAIN;
}
int32_t pthread_key_delete(ScePthreadKey key) {
    if (key < 1 || key > kKeysMax) return kEINVAL;
    const std::lock_guard<std::mutex> guard(keys_lock());
    if (!key_slots()[key].used) return kEINVAL;
    key_slots()[key] = {};
    return 0;
}
void* pthread_getspecific(ScePthreadKey key) {
    if (!valid_key(key)) return nullptr;
    const auto it = t_specific.find(key);
    return it == t_specific.end() ? nullptr : it->second;
}
int32_t pthread_setspecific(ScePthreadKey key, const void* value) {
    if (!valid_key(key)) return kEINVAL;
    t_specific[key] = const_cast<void*>(value);
    return 0;
}

// ---- once ---------------------------------------------------------------------------------------
namespace {
constexpr int32_t kOnceNeedsInit = 0, kOnceDone = 1, kOnceRunning = 2;
std::mutex g_once_lock;
std::condition_variable g_once_cv;
}  // namespace

int32_t pthread_once(ScePthreadOnce* once, GuestOnceRoutine routine) {
    if (once == nullptr || routine == nullptr) return kEINVAL;
    if (__atomic_load_n(&once->state, __ATOMIC_ACQUIRE) == kOnceDone) return 0;
    {
        std::unique_lock<std::mutex> lk(g_once_lock);
        if (once->state == kOnceRunning) thread_may_block();
        g_once_cv.wait(lk, [once] { return once->state != kOnceRunning; });
        if (once->state == kOnceDone) return 0;
        once->state = kOnceRunning;
    }
    routine();
    {
        const std::lock_guard<std::mutex> guard(g_once_lock);
        __atomic_store_n(&once->state, kOnceDone, __ATOMIC_RELEASE);
    }
    g_once_cv.notify_all();
    return 0;
}

// ---- rwlocks ------------------------------------------------------------------------------------
int32_t pthread_rwlockattr_init(ScePthreadRwlockattr* attr) {
    if (attr == nullptr) return kEINVAL;
    *attr = new PthreadRwlockattr;
    return 0;
}
int32_t pthread_rwlockattr_destroy(ScePthreadRwlockattr* attr) {
    if (attr == nullptr || *attr == nullptr) return kEINVAL;
    delete *attr;
    *attr = nullptr;
    return 0;
}
int32_t pthread_rwlockattr_settype_np(ScePthreadRwlockattr* attr, int32_t type) {
    if (attr == nullptr || *attr == nullptr) return kEINVAL;
    (*attr)->type = type;
    return 0;
}
int32_t pthread_rwlockattr_gettype_np(const ScePthreadRwlockattr* attr, int32_t* type) {
    if (attr == nullptr || *attr == nullptr || type == nullptr) return kEINVAL;
    *type = (*attr)->type;
    return 0;
}
int32_t pthread_rwlock_init(ScePthreadRwlock* rw, const ScePthreadRwlockattr* /*attr: type not applied*/,
                            const char* name) {
    if (rw == nullptr) return kEINVAL;
    auto* r = new PthreadRwlock;
    if (name != nullptr) r->name = name;
    *rw = r;
    return 0;
}
int32_t pthread_rwlock_destroy(ScePthreadRwlock* rw) {
    if (rw == nullptr) return kEINVAL;
    if (*rw == nullptr) return 0;
    if (!(*rw)->lock.try_lock()) return kEBUSY;
    (*rw)->lock.unlock();
    delete *rw;
    *rw = nullptr;
    return 0;
}
int32_t pthread_rwlock_rdlock(ScePthreadRwlock* rw) {
    if (rw == nullptr) return kEINVAL;
    PthreadRwlock* r = resolve_static(rw);
    {
        const std::lock_guard<std::mutex> guard(r->state);
        if (r->writer == std::this_thread::get_id()) return kEDEADLK;
    }
    r->lock.lock_shared();
    return 0;
}
int32_t pthread_rwlock_tryrdlock(ScePthreadRwlock* rw) {
    if (rw == nullptr) return kEINVAL;
    return resolve_static(rw)->lock.try_lock_shared() ? 0 : kEBUSY;
}
int32_t pthread_rwlock_wrlock(ScePthreadRwlock* rw) {
    if (rw == nullptr) return kEINVAL;
    PthreadRwlock* r = resolve_static(rw);
    {
        const std::lock_guard<std::mutex> guard(r->state);
        if (r->writer == std::this_thread::get_id()) return kEDEADLK;
    }
    r->lock.lock();
    const std::lock_guard<std::mutex> guard(r->state);
    r->writer = std::this_thread::get_id();
    return 0;
}
int32_t pthread_rwlock_trywrlock(ScePthreadRwlock* rw) {
    if (rw == nullptr) return kEINVAL;
    PthreadRwlock* r = resolve_static(rw);
    if (!r->lock.try_lock()) return kEBUSY;
    const std::lock_guard<std::mutex> guard(r->state);
    r->writer = std::this_thread::get_id();
    return 0;
}
int32_t pthread_rwlock_unlock(ScePthreadRwlock* rw) {
    if (rw == nullptr || *rw == nullptr) return kEINVAL;
    PthreadRwlock* r = *rw;
    bool exclusive = false;
    {
        const std::lock_guard<std::mutex> guard(r->state);
        if (r->writer == std::this_thread::get_id()) {
            r->writer = std::thread::id();
            exclusive = true;
        }
    }
    if (exclusive) {
        r->lock.unlock();
    } else {
        r->lock.unlock_shared();
    }
    return 0;
}

// ---- sce layer --------------------------------------------------------------------------------
int32_t scePthreadAttrInit(ScePthreadAttr* a) { return sce_error(pthread_attr_init(a)); }
int32_t scePthreadAttrDestroy(ScePthreadAttr* a) { return sce_error(pthread_attr_destroy(a)); }
int32_t scePthreadAttrSetdetachstate(ScePthreadAttr* a, int32_t s) { return sce_error(pthread_attr_setdetachstate(a, s)); }
int32_t scePthreadAttrSetstacksize(ScePthreadAttr* a, uint64_t s) { return sce_error(pthread_attr_setstacksize(a, s)); }
int32_t scePthreadAttrSetschedparam(ScePthreadAttr* a, const SceSchedParam* p) {
    return sce_error(pthread_attr_setschedparam(a, p));
}
int32_t scePthreadAttrGetschedparam(const ScePthreadAttr* a, SceSchedParam* p) {
    return sce_error(pthread_attr_getschedparam(a, p));
}
int32_t scePthreadAttrSetschedpolicy(ScePthreadAttr* a, int32_t p) { return sce_error(pthread_attr_setschedpolicy(a, p)); }
int32_t scePthreadAttrSetinheritsched(ScePthreadAttr* a, int32_t i) {
    return sce_error(pthread_attr_setinheritsched(a, i));
}
int32_t scePthreadAttrSetaffinity(ScePthreadAttr* a, uint64_t m) { return sce_error(pthread_attr_setaffinity(a, m)); }
int32_t scePthreadAttrGetaffinity(const ScePthreadAttr* a, uint64_t* m) { return sce_error(pthread_attr_getaffinity(a, m)); }
int32_t scePthreadAttrGet(ScePthread t, ScePthreadAttr* a) { return sce_error(pthread_attr_get(t, a)); }
int32_t scePthreadCreate(ScePthread* t, const ScePthreadAttr* a, GuestThreadEntry e, void* arg, const char* name) {
    return sce_error(pthread_create(t, a, e, arg, name));
}
int32_t scePthreadJoin(ScePthread t, void** v) { return sce_error(pthread_join(t, v)); }
int32_t scePthreadDetach(ScePthread t) { return sce_error(pthread_detach(t)); }
ScePthread scePthreadSelf() { return pthread_self(); }
int32_t scePthreadEqual(ScePthread a, ScePthread b) { return a == b ? 1 : 0; }
void scePthreadExit(void* value) { pthread_exit(value); }
void scePthreadYield() {
    thread_may_block();
    std::this_thread::yield();
}
int32_t sched_yield() {
    thread_may_block();
    std::this_thread::yield();
    return 0;
}
int32_t scePthreadGetprio(ScePthread t, int32_t* p) { return sce_error(pthread_getprio(t, p)); }
int32_t scePthreadSetprio(ScePthread t, int32_t p) { return sce_error(pthread_setprio(t, p)); }
int32_t scePthreadGetaffinity(ScePthread t, uint64_t* m) { return sce_error(pthread_getaffinity(t, m)); }
int32_t scePthreadSetaffinity(ScePthread t, uint64_t m) { return sce_error(pthread_setaffinity(t, m)); }
int32_t scePthreadCondattrInit(ScePthreadCondattr* a) { return sce_error(pthread_condattr_init(a)); }
int32_t scePthreadCondattrDestroy(ScePthreadCondattr* a) { return sce_error(pthread_condattr_destroy(a)); }
int32_t scePthreadCondattrGetclock(const ScePthreadCondattr* a, int32_t* c) {
    return sce_error(pthread_condattr_getclock(a, c));
}
int32_t scePthreadCondattrSetclock(ScePthreadCondattr* a, int32_t c) { return sce_error(pthread_condattr_setclock(a, c)); }
int32_t scePthreadCondattrGetpshared(const ScePthreadCondattr* a, int32_t* p) {
    return sce_error(pthread_condattr_getpshared(a, p));
}
int32_t scePthreadCondattrSetpshared(ScePthreadCondattr* a, int32_t p) {
    return sce_error(pthread_condattr_setpshared(a, p));
}
int32_t scePthreadCondInit(ScePthreadCond* c, const ScePthreadCondattr* a, const char* n) {
    return sce_error(pthread_cond_init(c, a, n));
}
int32_t scePthreadCondDestroy(ScePthreadCond* c) { return sce_error(pthread_cond_destroy(c)); }
int32_t scePthreadCondSignal(ScePthreadCond* c) { return sce_error(pthread_cond_signal(c)); }
int32_t scePthreadCondBroadcast(ScePthreadCond* c) { return sce_error(pthread_cond_broadcast(c)); }
int32_t scePthreadCondWait(ScePthreadCond* c, ScePthreadMutex* m) { return sce_error(pthread_cond_wait(c, m)); }
int32_t scePthreadCondTimedwait(ScePthreadCond* c, ScePthreadMutex* m, uint32_t usec) {
    return sce_error(pthread_cond_timedwait_usec(c, m, usec));
}
int32_t scePthreadKeyCreate(ScePthreadKey* key, GuestKeyDestructor d) { return sce_error(pthread_key_create(key, d)); }
int32_t scePthreadKeyDelete(ScePthreadKey key) { return sce_error(pthread_key_delete(key)); }
void* scePthreadGetspecific(ScePthreadKey key) { return pthread_getspecific(key); }
int32_t scePthreadSetspecific(ScePthreadKey key, const void* v) { return sce_error(pthread_setspecific(key, v)); }
int32_t scePthreadOnce(ScePthreadOnce* once, GuestOnceRoutine r) { return sce_error(pthread_once(once, r)); }
int32_t scePthreadRwlockattrInit(ScePthreadRwlockattr* a) { return sce_error(pthread_rwlockattr_init(a)); }
int32_t scePthreadRwlockattrDestroy(ScePthreadRwlockattr* a) { return sce_error(pthread_rwlockattr_destroy(a)); }
int32_t scePthreadRwlockattrSettype(ScePthreadRwlockattr* a, int32_t t) {
    return sce_error(pthread_rwlockattr_settype_np(a, t));
}
int32_t scePthreadRwlockInit(ScePthreadRwlock* r, const ScePthreadRwlockattr* a, const char* n) {
    return sce_error(pthread_rwlock_init(r, a, n));
}
int32_t scePthreadRwlockDestroy(ScePthreadRwlock* r) { return sce_error(pthread_rwlock_destroy(r)); }
int32_t scePthreadRwlockRdlock(ScePthreadRwlock* r) { return sce_error(pthread_rwlock_rdlock(r)); }
int32_t scePthreadRwlockTryrdlock(ScePthreadRwlock* r) { return sce_error(pthread_rwlock_tryrdlock(r)); }
int32_t scePthreadRwlockWrlock(ScePthreadRwlock* r) { return sce_error(pthread_rwlock_wrlock(r)); }
int32_t scePthreadRwlockTrywrlock(ScePthreadRwlock* r) { return sce_error(pthread_rwlock_trywrlock(r)); }
int32_t scePthreadRwlockUnlock(ScePthreadRwlock* r) { return sce_error(pthread_rwlock_unlock(r)); }

}  // namespace ps4::libkernel

// ---- Guest entry points -----------------------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrInit(k::ScePthreadAttr* a) {
    return ps4::guest_call<&k::scePthreadAttrInit>("scePthreadAttrInit", a);
}
PS4_REGISTER_NID("nsYoNRywwNg", "scePthreadAttrInit", scePthreadAttrInit);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrDestroy(k::ScePthreadAttr* a) {
    return ps4::guest_call<&k::scePthreadAttrDestroy>("scePthreadAttrDestroy", a);
}
PS4_REGISTER_NID("62KCwEMmzcM", "scePthreadAttrDestroy", scePthreadAttrDestroy);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrSetdetachstate(k::ScePthreadAttr* a, int32_t s) {
    return ps4::guest_call<&k::scePthreadAttrSetdetachstate>("scePthreadAttrSetdetachstate", a, s);
}
PS4_REGISTER_NID("-Wreprtu0Qs", "scePthreadAttrSetdetachstate", scePthreadAttrSetdetachstate);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrSetstacksize(k::ScePthreadAttr* a, uint64_t s) {
    return ps4::guest_call<&k::scePthreadAttrSetstacksize>("scePthreadAttrSetstacksize", a, s);
}
PS4_REGISTER_NID("UTXzJbWhhTE", "scePthreadAttrSetstacksize", scePthreadAttrSetstacksize);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrSetschedparam(k::ScePthreadAttr* a, const k::SceSchedParam* p) {
    return ps4::guest_call<&k::scePthreadAttrSetschedparam>("scePthreadAttrSetschedparam", a, p);
}
PS4_REGISTER_NID("DzES9hQF4f4", "scePthreadAttrSetschedparam", scePthreadAttrSetschedparam);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrGetschedparam(const k::ScePthreadAttr* a, k::SceSchedParam* p) {
    return ps4::guest_call<&k::scePthreadAttrGetschedparam>("scePthreadAttrGetschedparam", a, p);
}
PS4_REGISTER_NID("FXPWHNk8Of0", "scePthreadAttrGetschedparam", scePthreadAttrGetschedparam);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrSetschedpolicy(k::ScePthreadAttr* a, int32_t p) {
    return ps4::guest_call<&k::scePthreadAttrSetschedpolicy>("scePthreadAttrSetschedpolicy", a, p);
}
PS4_REGISTER_NID("4+h9EzwKF4I", "scePthreadAttrSetschedpolicy", scePthreadAttrSetschedpolicy);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrSetinheritsched(k::ScePthreadAttr* a, int32_t i) {
    return ps4::guest_call<&k::scePthreadAttrSetinheritsched>("scePthreadAttrSetinheritsched", a, i);
}
PS4_REGISTER_NID("eXbUSpEaTsA", "scePthreadAttrSetinheritsched", scePthreadAttrSetinheritsched);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrSetaffinity(k::ScePthreadAttr* a, uint64_t m) {
    return ps4::guest_call<&k::scePthreadAttrSetaffinity>("scePthreadAttrSetaffinity", a, m);
}
PS4_REGISTER_NID("3qxgM4ezETA", "scePthreadAttrSetaffinity", scePthreadAttrSetaffinity);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrGetaffinity(const k::ScePthreadAttr* a, uint64_t* m) {
    return ps4::guest_call<&k::scePthreadAttrGetaffinity>("scePthreadAttrGetaffinity", a, m);
}
PS4_REGISTER_NID("8+s5BzZjxSg", "scePthreadAttrGetaffinity", scePthreadAttrGetaffinity);

PS4_API int32_t PS4_SYSV_ABI scePthreadAttrGet(k::ScePthread t, k::ScePthreadAttr* a) {
    return ps4::guest_call<&k::scePthreadAttrGet>("scePthreadAttrGet", t, a);
}
PS4_REGISTER_NID("x1X76arYMxU", "scePthreadAttrGet", scePthreadAttrGet);

PS4_API int32_t PS4_SYSV_ABI scePthreadCreate(k::ScePthread* t, const k::ScePthreadAttr* a, k::GuestThreadEntry e,
                                              void* arg, const char* name) {
    return ps4::guest_call<&k::scePthreadCreate>("scePthreadCreate", t, a, e, arg, name);
}
PS4_REGISTER_NID("6UgtwV+0zb4", "scePthreadCreate", scePthreadCreate);

PS4_API int32_t PS4_SYSV_ABI scePthreadJoin(k::ScePthread t, void** v) {
    return ps4::guest_call<&k::scePthreadJoin>("scePthreadJoin", t, v);
}
PS4_REGISTER_NID("onNY9Byn-W8", "scePthreadJoin", scePthreadJoin);

PS4_API int32_t PS4_SYSV_ABI scePthreadDetach(k::ScePthread t) {
    return ps4::guest_call<&k::scePthreadDetach>("scePthreadDetach", t);
}
PS4_REGISTER_NID("4qGrR6eoP9Y", "scePthreadDetach", scePthreadDetach);

PS4_API k::ScePthread PS4_SYSV_ABI scePthreadSelf(void) {
    return ps4::guest_call<&k::scePthreadSelf>("scePthreadSelf");
}
PS4_REGISTER_NID("aI+OeCz8xrQ", "scePthreadSelf", scePthreadSelf);

PS4_API int32_t PS4_SYSV_ABI scePthreadEqual(k::ScePthread a, k::ScePthread b) {
    return ps4::guest_call<&k::scePthreadEqual>("scePthreadEqual", a, b);
}
PS4_REGISTER_NID("3PtV6p3QNX4", "scePthreadEqual", scePthreadEqual);

PS4_API void PS4_SYSV_ABI scePthreadExit(void* value) {
    ps4::guest_call<&k::scePthreadExit>("scePthreadExit", value);
}
PS4_REGISTER_NID("3kg7rT0NQIs", "scePthreadExit", scePthreadExit);

PS4_API void PS4_SYSV_ABI scePthreadYield(void) { ps4::guest_call<&k::scePthreadYield>("scePthreadYield"); }
PS4_REGISTER_NID("T72hz6ffq08", "scePthreadYield", scePthreadYield);

PS4_API int32_t PS4_SYSV_ABI ps4_sched_yield(void) { return ps4::guest_call<&k::sched_yield>("sched_yield"); }
PS4_REGISTER_NID("6XG4B33N09g", "sched_yield", ps4_sched_yield);

PS4_API int32_t PS4_SYSV_ABI scePthreadGetprio(k::ScePthread t, int32_t* p) {
    return ps4::guest_call<&k::scePthreadGetprio>("scePthreadGetprio", t, p);
}
PS4_REGISTER_NID("1tKyG7RlMJo", "scePthreadGetprio", scePthreadGetprio);

PS4_API int32_t PS4_SYSV_ABI scePthreadSetprio(k::ScePthread t, int32_t p) {
    return ps4::guest_call<&k::scePthreadSetprio>("scePthreadSetprio", t, p);
}
PS4_REGISTER_NID("W0Hpm2X0uPE", "scePthreadSetprio", scePthreadSetprio);

PS4_API int32_t PS4_SYSV_ABI scePthreadGetaffinity(k::ScePthread t, uint64_t* m) {
    return ps4::guest_call<&k::scePthreadGetaffinity>("scePthreadGetaffinity", t, m);
}
PS4_REGISTER_NID("rcrVFJsQWRY", "scePthreadGetaffinity", scePthreadGetaffinity);

PS4_API int32_t PS4_SYSV_ABI scePthreadSetaffinity(k::ScePthread t, uint64_t m) {
    return ps4::guest_call<&k::scePthreadSetaffinity>("scePthreadSetaffinity", t, m);
}
PS4_REGISTER_NID("bt3CTBKmGyI", "scePthreadSetaffinity", scePthreadSetaffinity);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondInit(k::ScePthreadCond* c, const k::ScePthreadCondattr* a, const char* n) {
    return ps4::guest_call<&k::scePthreadCondInit>("scePthreadCondInit", c, a, n);
}
PS4_REGISTER_NID("2Tb92quprl0", "scePthreadCondInit", scePthreadCondInit);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondDestroy(k::ScePthreadCond* c) {
    return ps4::guest_call<&k::scePthreadCondDestroy>("scePthreadCondDestroy", c);
}
PS4_REGISTER_NID("g+PZd2hiacg", "scePthreadCondDestroy", scePthreadCondDestroy);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondSignal(k::ScePthreadCond* c) {
    return ps4::guest_call<&k::scePthreadCondSignal>("scePthreadCondSignal", c);
}
PS4_REGISTER_NID("kDh-NfxgMtE", "scePthreadCondSignal", scePthreadCondSignal);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondBroadcast(k::ScePthreadCond* c) {
    return ps4::guest_call<&k::scePthreadCondBroadcast>("scePthreadCondBroadcast", c);
}
PS4_REGISTER_NID("JGgj7Uvrl+A", "scePthreadCondBroadcast", scePthreadCondBroadcast);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondWait(k::ScePthreadCond* c, k::ScePthreadMutex* m) {
    return ps4::guest_call<&k::scePthreadCondWait>("scePthreadCondWait", c, m);
}
PS4_REGISTER_NID("WKAXJ4XBPQ4", "scePthreadCondWait", scePthreadCondWait);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondTimedwait(k::ScePthreadCond* c, k::ScePthreadMutex* m, uint32_t usec) {
    return ps4::guest_call<&k::scePthreadCondTimedwait>("scePthreadCondTimedwait", c, m, usec);
}
PS4_REGISTER_NID("BmMjYxmew1w", "scePthreadCondTimedwait", scePthreadCondTimedwait);

PS4_API int32_t PS4_SYSV_ABI scePthreadKeyCreate(k::ScePthreadKey* key, k::GuestKeyDestructor d) {
    return ps4::guest_call<&k::scePthreadKeyCreate>("scePthreadKeyCreate", key, d);
}
PS4_REGISTER_NID("geDaqgH9lTg", "scePthreadKeyCreate", scePthreadKeyCreate);

PS4_API int32_t PS4_SYSV_ABI scePthreadKeyDelete(k::ScePthreadKey key) {
    return ps4::guest_call<&k::scePthreadKeyDelete>("scePthreadKeyDelete", key);
}
PS4_REGISTER_NID("PrdHuuDekhY", "scePthreadKeyDelete", scePthreadKeyDelete);

PS4_API void* PS4_SYSV_ABI scePthreadGetspecific(k::ScePthreadKey key) {
    return ps4::guest_call<&k::scePthreadGetspecific>("scePthreadGetspecific", key);
}
PS4_REGISTER_NID("eoht7mQOCmo", "scePthreadGetspecific", scePthreadGetspecific);

PS4_API int32_t PS4_SYSV_ABI scePthreadSetspecific(k::ScePthreadKey key, const void* v) {
    return ps4::guest_call<&k::scePthreadSetspecific>("scePthreadSetspecific", key, v);
}
PS4_REGISTER_NID("+BzXYkqYeLE", "scePthreadSetspecific", scePthreadSetspecific);

PS4_API int32_t PS4_SYSV_ABI scePthreadOnce(k::ScePthreadOnce* once, k::GuestOnceRoutine r) {
    return ps4::guest_call<&k::scePthreadOnce>("scePthreadOnce", once, r);
}
PS4_REGISTER_NID("14bOACANTBo", "scePthreadOnce", scePthreadOnce);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockattrInit(k::ScePthreadRwlockattr* a) {
    return ps4::guest_call<&k::scePthreadRwlockattrInit>("scePthreadRwlockattrInit", a);
}
PS4_REGISTER_NID("yOfGg-I1ZII", "scePthreadRwlockattrInit", scePthreadRwlockattrInit);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockattrDestroy(k::ScePthreadRwlockattr* a) {
    return ps4::guest_call<&k::scePthreadRwlockattrDestroy>("scePthreadRwlockattrDestroy", a);
}
PS4_REGISTER_NID("i2ifZ3fS2fo", "scePthreadRwlockattrDestroy", scePthreadRwlockattrDestroy);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockattrSettype(k::ScePthreadRwlockattr* a, int32_t t) {
    return ps4::guest_call<&k::scePthreadRwlockattrSettype>("scePthreadRwlockattrSettype", a, t);
}
PS4_REGISTER_NID("h-OifiouBd8", "scePthreadRwlockattrSettype", scePthreadRwlockattrSettype);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockInit(k::ScePthreadRwlock* r, const k::ScePthreadRwlockattr* a,
                                                  const char* n) {
    return ps4::guest_call<&k::scePthreadRwlockInit>("scePthreadRwlockInit", r, a, n);
}
PS4_REGISTER_NID("6ULAa0fq4jA", "scePthreadRwlockInit", scePthreadRwlockInit);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockDestroy(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::scePthreadRwlockDestroy>("scePthreadRwlockDestroy", r);
}
PS4_REGISTER_NID("BB+kb08Tl9A", "scePthreadRwlockDestroy", scePthreadRwlockDestroy);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockRdlock(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::scePthreadRwlockRdlock>("scePthreadRwlockRdlock", r);
}
PS4_REGISTER_NID("Ox9i0c7L5w0", "scePthreadRwlockRdlock", scePthreadRwlockRdlock);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockTryrdlock(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::scePthreadRwlockTryrdlock>("scePthreadRwlockTryrdlock", r);
}
PS4_REGISTER_NID("XD3mDeybCnk", "scePthreadRwlockTryrdlock", scePthreadRwlockTryrdlock);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockWrlock(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::scePthreadRwlockWrlock>("scePthreadRwlockWrlock", r);
}
PS4_REGISTER_NID("mqdNorrB+gI", "scePthreadRwlockWrlock", scePthreadRwlockWrlock);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockTrywrlock(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::scePthreadRwlockTrywrlock>("scePthreadRwlockTrywrlock", r);
}
PS4_REGISTER_NID("bIHoZCTomsI", "scePthreadRwlockTrywrlock", scePthreadRwlockTrywrlock);

PS4_API int32_t PS4_SYSV_ABI scePthreadRwlockUnlock(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::scePthreadRwlockUnlock>("scePthreadRwlockUnlock", r);
}
PS4_REGISTER_NID("+L98PIbGttk", "scePthreadRwlockUnlock", scePthreadRwlockUnlock);

// POSIX names (the title's own code uses some of them): errno results.
PS4_API int32_t PS4_SYSV_ABI ps4_pthread_attr_init(k::ScePthreadAttr* a) {
    return ps4::guest_call<&k::pthread_attr_init>("pthread_attr_init", a);
}
PS4_REGISTER_NID("wtkt-teR1so", "pthread_attr_init", ps4_pthread_attr_init);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_attr_setdetachstate(k::ScePthreadAttr* a, int32_t s) {
    return ps4::guest_call<&k::pthread_attr_setdetachstate>("pthread_attr_setdetachstate", a, s);
}
PS4_REGISTER_NID("E+tyo3lp5Lw", "pthread_attr_setdetachstate", ps4_pthread_attr_setdetachstate);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_create_name_np(k::ScePthread* t, const k::ScePthreadAttr* a,
                                                        k::GuestThreadEntry e, void* arg, const char* name) {
    return ps4::guest_call<&k::pthread_create>("pthread_create_name_np", t, a, e, arg, name);
}
PS4_REGISTER_NID("Jmi+9w9u0E4", "pthread_create_name_np", ps4_pthread_create_name_np);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_join(k::ScePthread t, void** v) {
    return ps4::guest_call<&k::pthread_join>("pthread_join", t, v);
}
PS4_REGISTER_NID("h9CcP3J0oVM", "pthread_join", ps4_pthread_join);

PS4_API void PS4_SYSV_ABI ps4__sceKernelSetThreadDtors(k::GuestThreadDtors dtors) {
    ps4::guest_call<&k::set_thread_dtors>("_sceKernelSetThreadDtors", dtors);
}
PS4_REGISTER_NID("rNhWz+lvOMU", "_sceKernelSetThreadDtors", ps4__sceKernelSetThreadDtors);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_cond_broadcast(k::ScePthreadCond* c) {
    return ps4::guest_call<&k::pthread_cond_broadcast>("pthread_cond_broadcast", c);
}
PS4_REGISTER_NID("mkx2fVhNMsg", "pthread_cond_broadcast", ps4_pthread_cond_broadcast);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_cond_wait(k::ScePthreadCond* c, k::ScePthreadMutex* m) {
    return ps4::guest_call<&k::pthread_cond_wait>("pthread_cond_wait", c, m);
}
PS4_REGISTER_NID("Op8TBGY5KHg", "pthread_cond_wait", ps4_pthread_cond_wait);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_rwlock_rdlock(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::pthread_rwlock_rdlock>("pthread_rwlock_rdlock", r);
}
PS4_REGISTER_NID("iGjsr1WAtI0", "pthread_rwlock_rdlock", ps4_pthread_rwlock_rdlock);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_rwlock_wrlock(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::pthread_rwlock_wrlock>("pthread_rwlock_wrlock", r);
}
PS4_REGISTER_NID("sIlRvQqsN2Y", "pthread_rwlock_wrlock", ps4_pthread_rwlock_wrlock);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_rwlock_unlock(k::ScePthreadRwlock* r) {
    return ps4::guest_call<&k::pthread_rwlock_unlock>("pthread_rwlock_unlock", r);
}
PS4_REGISTER_NID("EgmLo6EWgso", "pthread_rwlock_unlock", ps4_pthread_rwlock_unlock);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_attr_destroy(k::ScePthreadAttr* a) {
    return ps4::guest_call<&k::pthread_attr_destroy>("pthread_attr_destroy", a);
}
PS4_REGISTER_NID("zHchY8ft5pk", "pthread_attr_destroy", ps4_pthread_attr_destroy);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_attr_setschedparam(k::ScePthreadAttr* a, const k::SceSchedParam* p) {
    return ps4::guest_call<&k::pthread_attr_setschedparam>("pthread_attr_setschedparam", a, p);
}
PS4_REGISTER_NID("euKRgm0Vn2M", "pthread_attr_setschedparam", ps4_pthread_attr_setschedparam);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_attr_setstacksize(k::ScePthreadAttr* a, uint64_t s) {
    return ps4::guest_call<&k::pthread_attr_setstacksize>("pthread_attr_setstacksize", a, s);
}
PS4_REGISTER_NID("2Q0z6rnBrTE", "pthread_attr_setstacksize", ps4_pthread_attr_setstacksize);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_cond_destroy(k::ScePthreadCond* c) {
    return ps4::guest_call<&k::pthread_cond_destroy>("pthread_cond_destroy", c);
}
PS4_REGISTER_NID("RXXqi4CtF8w", "pthread_cond_destroy", ps4_pthread_cond_destroy);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_cond_init(k::ScePthreadCond* c, const k::ScePthreadCondattr* a) {
    return ps4::guest_call<&k::pthread_cond_init>("pthread_cond_init", c, a, static_cast<const char*>(nullptr));
}
PS4_REGISTER_NID("0TyVk4MSLt0", "pthread_cond_init", ps4_pthread_cond_init);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondattrInit(k::ScePthreadCondattr* a) {
    return ps4::guest_call<&k::scePthreadCondattrInit>("scePthreadCondattrInit", a);
}
PS4_REGISTER_NID("m5-2bsNfv7s", "scePthreadCondattrInit", scePthreadCondattrInit);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondattrDestroy(k::ScePthreadCondattr* a) {
    return ps4::guest_call<&k::scePthreadCondattrDestroy>("scePthreadCondattrDestroy", a);
}
PS4_REGISTER_NID("waPcxYiR3WA", "scePthreadCondattrDestroy", scePthreadCondattrDestroy);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondattrGetclock(const k::ScePthreadCondattr* a, int32_t* c) {
    return ps4::guest_call<&k::scePthreadCondattrGetclock>("scePthreadCondattrGetclock", a, c);
}
PS4_REGISTER_NID("6qM3kO5S3Oo", "scePthreadCondattrGetclock", scePthreadCondattrGetclock);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondattrSetclock(k::ScePthreadCondattr* a, int32_t c) {
    return ps4::guest_call<&k::scePthreadCondattrSetclock>("scePthreadCondattrSetclock", a, c);
}
PS4_REGISTER_NID("c-bxj027czs", "scePthreadCondattrSetclock", scePthreadCondattrSetclock);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondattrGetpshared(const k::ScePthreadCondattr* a, int32_t* p) {
    return ps4::guest_call<&k::scePthreadCondattrGetpshared>("scePthreadCondattrGetpshared", a, p);
}
PS4_REGISTER_NID("Dn-DRWi9t54", "scePthreadCondattrGetpshared", scePthreadCondattrGetpshared);

PS4_API int32_t PS4_SYSV_ABI scePthreadCondattrSetpshared(k::ScePthreadCondattr* a, int32_t p) {
    return ps4::guest_call<&k::scePthreadCondattrSetpshared>("scePthreadCondattrSetpshared", a, p);
}
PS4_REGISTER_NID("6xMew9+rZwI", "scePthreadCondattrSetpshared", scePthreadCondattrSetpshared);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_condattr_init(k::ScePthreadCondattr* a) {
    return ps4::guest_call<&k::pthread_condattr_init>("pthread_condattr_init", a);
}
PS4_REGISTER_NID("mKoTx03HRWA", "pthread_condattr_init", ps4_pthread_condattr_init);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_condattr_destroy(k::ScePthreadCondattr* a) {
    return ps4::guest_call<&k::pthread_condattr_destroy>("pthread_condattr_destroy", a);
}
PS4_REGISTER_NID("dJcuQVn6-Iw", "pthread_condattr_destroy", ps4_pthread_condattr_destroy);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_condattr_getclock(const k::ScePthreadCondattr* a, int32_t* c) {
    return ps4::guest_call<&k::pthread_condattr_getclock>("pthread_condattr_getclock", a, c);
}
PS4_REGISTER_NID("cTDYxTUNPhM", "pthread_condattr_getclock", ps4_pthread_condattr_getclock);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_condattr_setclock(k::ScePthreadCondattr* a, int32_t c) {
    return ps4::guest_call<&k::pthread_condattr_setclock>("pthread_condattr_setclock", a, c);
}
PS4_REGISTER_NID("EjllaAqAPZo", "pthread_condattr_setclock", ps4_pthread_condattr_setclock);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_condattr_getpshared(const k::ScePthreadCondattr* a, int32_t* p) {
    return ps4::guest_call<&k::pthread_condattr_getpshared>("pthread_condattr_getpshared", a, p);
}
PS4_REGISTER_NID("h0qUqSuOmC8", "pthread_condattr_getpshared", ps4_pthread_condattr_getpshared);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_condattr_setpshared(k::ScePthreadCondattr* a, int32_t p) {
    return ps4::guest_call<&k::pthread_condattr_setpshared>("pthread_condattr_setpshared", a, p);
}
PS4_REGISTER_NID("3BpP850hBT4", "pthread_condattr_setpshared", ps4_pthread_condattr_setpshared);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_cond_signal(k::ScePthreadCond* c) {
    return ps4::guest_call<&k::pthread_cond_signal>("pthread_cond_signal", c);
}
PS4_REGISTER_NID("2MOy+rUfuhQ", "pthread_cond_signal", ps4_pthread_cond_signal);

PS4_API int32_t PS4_SYSV_ABI ps4_pthread_create(k::ScePthread* t, const k::ScePthreadAttr* a, k::GuestThreadEntry e, void* arg) {
    return ps4::guest_call<&k::pthread_create>("pthread_create", t, a, e, arg, static_cast<const char*>(nullptr));
}
PS4_REGISTER_NID("OxhIB8LB-PQ", "pthread_create", ps4_pthread_create);

PS4_API void PS4_SYSV_ABI ps4_pthread_exit(void* value) {
    ps4::guest_call<&k::pthread_exit>("pthread_exit", value);
}
PS4_REGISTER_NID("FJrT5LuUBAU", "pthread_exit", ps4_pthread_exit);

PS4_API k::ScePthread PS4_SYSV_ABI ps4_pthread_self(void) {
    return ps4::guest_call<&k::pthread_self>("pthread_self");
}
PS4_REGISTER_NID("EotR8a3ASf4", "pthread_self", ps4_pthread_self);

}  // extern "C"
