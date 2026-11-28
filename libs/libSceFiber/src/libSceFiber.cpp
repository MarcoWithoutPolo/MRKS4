// libSceFiber: hand-written functions. Generated stubs live in libSceFiber_stubs.gen.cpp.
// The model is described in ps4/libSceFiber.h.

#include "ps4/libSceFiber.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <sys/mman.h>
#  include <ucontext.h>
#endif

namespace ps4::libSceFiber {
namespace {

/// Room for our native frames (guest_call, the libraries a fiber calls) on top of the size
/// the title asked for.
constexpr uint64_t kNativeStackMargin = 0x40000;

enum class State { Ready, Running, Suspended };

struct Fiber {
    void* handle = nullptr;  // the guest SceFiber
    std::string name;
    GuestFiberEntry entry = nullptr;
    uint64_t arg_on_initialize = 0;
    uint64_t first_arg = 0;           // arg_on_run of the first run
    uint64_t* resume_out = nullptr;   // where the argument of the next resume goes
    State state = State::Ready;
#if defined(_WIN32)
    LPVOID host = nullptr;
#else
    ucontext_t ctx{};
    void* stack = nullptr;
    size_t stack_size = 0;
#endif
};

struct ThreadFibers {
    Fiber* current = nullptr;            // the fiber running on this thread, if any
    uint64_t* run_return_out = nullptr;  // sceFiberRun's arg_on_return
#if defined(_WIN32)
    LPVOID host = nullptr;  // this thread as a host fiber
#else
    ucontext_t ctx{};
#endif
};

std::mutex g_lock;
std::unordered_map<void*, std::unique_ptr<Fiber>>& fibers() {
    static std::unordered_map<void*, std::unique_ptr<Fiber>> table;
    return table;
}

/// Not inlined: a fiber can resume on another thread, so the thread-local block must be
/// looked up again after every switch instead of reusing a cached address.
PS4_NOINLINE ThreadFibers& tls() {
    static thread_local ThreadFibers t;
    return t;
}

Fiber& find_locked(void* fiber, const char* fn) {
    auto it = fibers().find(fiber);
    if (it == fibers().end()) {
        throw std::runtime_error(std::string(fn) + ": fiber " + std::to_string(reinterpret_cast<uintptr_t>(fiber)) +
                                 " is not initialized");
    }
    return *it->second;
}

/// Hands `arg` to a fiber that is about to run.
void deliver(Fiber& f, uint64_t arg) {
    if (f.state == State::Ready) f.first_arg = arg;
    else if (f.resume_out != nullptr) *f.resume_out = arg;
    f.resume_out = nullptr;
}

[[noreturn]] void entry_returned(const Fiber& f) {
    ps4::guest_fatal("libSceFiber", ("the entry of fiber '" + f.name + "' returned (PS4 fibers must switch away)").c_str());
}

#if defined(_WIN32)
void WINAPI host_main(LPVOID p) {
    Fiber* f = static_cast<Fiber*>(p);
    f->entry(f->arg_on_initialize, f->first_arg);  // guest code, System V
    entry_returned(*f);
}

void create_host(Fiber& f, uint64_t context_size) {
    const SIZE_T reserve = static_cast<SIZE_T>(std::max<uint64_t>(context_size, 0x10000) + kNativeStackMargin);
    f.host = CreateFiberEx(0, reserve, FIBER_FLAG_FLOAT_SWITCH, &host_main, &f);
    if (f.host == nullptr) throw std::runtime_error("CreateFiberEx failed (error " + std::to_string(GetLastError()) + ")");
}
void destroy_host(Fiber& f) {
    if (f.host != nullptr) DeleteFiber(f.host);
    f.host = nullptr;
}
void ensure_thread_host(ThreadFibers& t) {
    if (t.host != nullptr) return;
    t.host = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
    if (t.host == nullptr) {
        throw std::runtime_error("ConvertThreadToFiberEx failed (error " + std::to_string(GetLastError()) + ")");
    }
}
void switch_from_thread(ThreadFibers&, Fiber& to) { SwitchToFiber(to.host); }
void switch_to_thread(Fiber&, ThreadFibers& t) { SwitchToFiber(t.host); }
void switch_fiber(Fiber&, Fiber& to) { SwitchToFiber(to.host); }
#else
thread_local Fiber* t_starting = nullptr;

void host_main() {
    Fiber* f = t_starting;
    f->entry(f->arg_on_initialize, f->first_arg);  // guest code, System V
    entry_returned(*f);
}

void create_host(Fiber& f, uint64_t context_size) {
    f.stack_size = static_cast<size_t>((std::max<uint64_t>(context_size, 0x10000) + kNativeStackMargin + 0xFFFF) & ~0xFFFFull);
    f.stack = mmap(nullptr, f.stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (f.stack == MAP_FAILED) throw std::runtime_error("cannot allocate a fiber stack");
    getcontext(&f.ctx);
    f.ctx.uc_stack.ss_sp = f.stack;
    f.ctx.uc_stack.ss_size = f.stack_size;
    f.ctx.uc_link = nullptr;
    makecontext(&f.ctx, &host_main, 0);
}
void destroy_host(Fiber& f) {
    if (f.stack != nullptr) munmap(f.stack, f.stack_size);
    f.stack = nullptr;
}
void start_or_switch(ucontext_t* from, Fiber& to) {
    t_starting = &to;  // read by host_main when `to` starts for the first time
    swapcontext(from, &to.ctx);
}
void switch_from_thread(ThreadFibers& t, Fiber& to) { start_or_switch(&t.ctx, to); }
void switch_to_thread(Fiber& from, ThreadFibers& t) { swapcontext(&from.ctx, &t.ctx); }
void switch_fiber(Fiber& from, Fiber& to) { start_or_switch(&from.ctx, to); }
#endif

}  // namespace

int32_t _sceFiberInitializeImpl(void* fiber, const char* name, GuestFiberEntry entry, uint64_t arg_on_initialize,
                                void* /*context: the host fiber has its own stack*/, uint64_t context_size,
                                const void* /*opt_param*/, uint32_t /*build_version*/) {
    if (fiber == nullptr || entry == nullptr) throw std::invalid_argument("_sceFiberInitializeImpl: null fiber or entry");
    auto f = std::make_unique<Fiber>();
    f->handle = fiber;
    if (name != nullptr) f->name.assign(name, strnlen(name, 31));
    f->entry = entry;
    f->arg_on_initialize = arg_on_initialize;
    const std::lock_guard<std::mutex> guard(g_lock);
    if (fibers().count(fiber) != 0) {
        throw std::runtime_error("_sceFiberInitializeImpl: fiber '" + f->name + "' is already initialized");
    }
    create_host(*f, context_size);
    fibers()[fiber] = std::move(f);
    return PS4_OK;
}

int32_t sceFiberFinalize(void* fiber) {
    const std::lock_guard<std::mutex> guard(g_lock);
    Fiber& f = find_locked(fiber, "sceFiberFinalize");
    if (f.state == State::Running) throw std::runtime_error("sceFiberFinalize: fiber '" + f.name + "' is running");
    destroy_host(f);
    fibers().erase(fiber);
    return PS4_OK;
}

int32_t sceFiberRun(void* fiber, uint64_t arg_on_run_to, uint64_t* arg_on_return) {
    ThreadFibers& t = tls();
    if (t.current != nullptr) {
        throw std::runtime_error("sceFiberRun: called from fiber '" + t.current->name + "' (use sceFiberSwitch)");
    }
    Fiber* f = nullptr;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        f = &find_locked(fiber, "sceFiberRun");
        if (f->state == State::Running) throw std::runtime_error("sceFiberRun: fiber '" + f->name + "' is already running");
#if defined(_WIN32)
        ensure_thread_host(t);  // ucontext needs no conversion
#endif
        deliver(*f, arg_on_run_to);
        f->state = State::Running;
    }
    t.run_return_out = arg_on_return;
    t.current = f;
    switch_from_thread(t, *f);
    return PS4_OK;  // a fiber returned to this thread; it stored *arg_on_return
}

int32_t sceFiberSwitch(void* fiber, uint64_t arg_on_run_to, uint64_t* arg_on_run) {
    ThreadFibers& t = tls();
    Fiber* self = t.current;
    if (self == nullptr) throw std::runtime_error("sceFiberSwitch: not called from a fiber");
    Fiber* to = nullptr;
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        to = &find_locked(fiber, "sceFiberSwitch");
        if (to == self || to->state == State::Running) {
            throw std::runtime_error("sceFiberSwitch: fiber '" + to->name + "' is already running");
        }
        deliver(*to, arg_on_run_to);
        to->state = State::Running;
        self->state = State::Suspended;
        self->resume_out = arg_on_run;
    }
    t.current = to;
    switch_fiber(*self, *to);
    return PS4_OK;  // resumed; the resumer stored *arg_on_run
}

int32_t sceFiberGetSelf(void** fiber) {
    if (fiber == nullptr) throw std::invalid_argument("sceFiberGetSelf: null output");
    const Fiber* self = tls().current;
    if (self == nullptr) throw std::runtime_error("sceFiberGetSelf: not called from a fiber");
    *fiber = self->handle;
    return PS4_OK;
}

int32_t sceFiberReturnToThread(uint64_t arg_on_return, uint64_t* arg_on_run) {
    ThreadFibers& t = tls();
    Fiber* self = t.current;
    if (self == nullptr) throw std::runtime_error("sceFiberReturnToThread: not called from a fiber");
    {
        const std::lock_guard<std::mutex> guard(g_lock);
        self->state = State::Suspended;
        self->resume_out = arg_on_run;
    }
    if (t.run_return_out != nullptr) *t.run_return_out = arg_on_return;
    t.run_return_out = nullptr;
    t.current = nullptr;
    switch_to_thread(*self, t);
    return PS4_OK;  // resumed (perhaps on another thread); the resumer stored *arg_on_run
}

}  // namespace ps4::libSceFiber

// ---- Guest entry points -------------------------------------------------------
namespace fb = ps4::libSceFiber;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI ps4__sceFiberInitializeImpl(void* fiber, const char* name, fb::GuestFiberEntry entry,
                                                         uint64_t arg_on_initialize, void* context,
                                                         uint64_t context_size, const void* opt_param,
                                                         uint32_t build_version) {
    return ps4::guest_call<&fb::_sceFiberInitializeImpl>("_sceFiberInitializeImpl", fiber, name, entry,
                                                         arg_on_initialize, context, context_size, opt_param,
                                                         build_version);
}
PS4_REGISTER_NID("hVYD7Ou2pCQ", "_sceFiberInitializeImpl", ps4__sceFiberInitializeImpl);

PS4_API int32_t PS4_SYSV_ABI sceFiberFinalize(void* fiber) {
    return ps4::guest_call<&fb::sceFiberFinalize>("sceFiberFinalize", fiber);
}
PS4_REGISTER_NID("JeNX5F-NzQU", "sceFiberFinalize", sceFiberFinalize);

PS4_API int32_t PS4_SYSV_ABI sceFiberRun(void* fiber, uint64_t arg_on_run_to, uint64_t* arg_on_return) {
    return ps4::guest_call<&fb::sceFiberRun>("sceFiberRun", fiber, arg_on_run_to, arg_on_return);
}
PS4_REGISTER_NID("a0LLrZWac0M", "sceFiberRun", sceFiberRun);

PS4_API int32_t PS4_SYSV_ABI sceFiberSwitch(void* fiber, uint64_t arg_on_run_to, uint64_t* arg_on_run) {
    return ps4::guest_call<&fb::sceFiberSwitch>("sceFiberSwitch", fiber, arg_on_run_to, arg_on_run);
}
PS4_REGISTER_NID("PFT2S-tJ7Uk", "sceFiberSwitch", sceFiberSwitch);

PS4_API int32_t PS4_SYSV_ABI sceFiberGetSelf(void** fiber) {
    return ps4::guest_call<&fb::sceFiberGetSelf>("sceFiberGetSelf", fiber);
}
PS4_REGISTER_NID("p+zLIOg27zU", "sceFiberGetSelf", sceFiberGetSelf);

PS4_API int32_t PS4_SYSV_ABI sceFiberReturnToThread(uint64_t arg_on_return, uint64_t* arg_on_run) {
    return ps4::guest_call<&fb::sceFiberReturnToThread>("sceFiberReturnToThread", arg_on_return, arg_on_run);
}
PS4_REGISTER_NID("B0ZX2hx9DMw", "sceFiberReturnToThread", sceFiberReturnToThread);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceFiber)
