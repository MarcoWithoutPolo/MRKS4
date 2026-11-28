#pragma once
// libSceFiber — clean-room native replacement for user-mode fibers (cooperative contexts a
// thread runs and switches between).
//
// Model (our own design): every PS4 fiber is a host fiber (Windows CreateFiberEx with
// FIBER_FLAG_FLOAT_SWITCH; ucontext on Linux), so stack bounds, exception unwinding and the
// floating-point control state stay correct while guest and native frames run on it. The
// host fiber has its own stack (at least the requested context size plus room for our native
// frames); the context buffer the title passes is not used as the stack. Fibers run on the
// calling thread and see its guest TLS; a suspended fiber may be resumed from another thread.
// The guest SceFiber object is only used as a handle: its bytes are not touched.
//
// Misuse whose PS4 error code is not documented in our references (running a running
// fiber, switching outside a fiber, finalizing a running one, an entry that returns) fails
// loudly instead of guessing a code.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceFiber {

/// A fiber's entry point (guest code, System V). It must never return: it ends by switching
/// away (sceFiberReturnToThread / sceFiberSwitch) and is finalized while suspended.
using GuestFiberEntry = void(PS4_SYSV_ABI*)(uint64_t arg_on_initialize, uint64_t arg_on_run);

/// Registers `fiber` (the title's SceFiber object, used as a handle) with its entry point and
/// argument. `context`/`context_size` are the title's stack buffer (only the size is used);
/// `opt_param` and the SDK `build_version` are accepted and not interpreted. The name keeps
/// 31 characters. Throws on a null fiber or entry, or a fiber that is already initialized.
PS4_API int32_t _sceFiberInitializeImpl(void* fiber, const char* name, GuestFiberEntry entry, uint64_t arg_on_initialize,
                                        void* context, uint64_t context_size, const void* opt_param,
                                        uint32_t build_version);
/// Forgets a fiber that is not running (never run, or suspended). Throws otherwise.
PS4_API int32_t sceFiberFinalize(void* fiber);
/// From a thread (not a fiber): runs `fiber` until a fiber returns to this thread with
/// sceFiberReturnToThread, whose argument lands in *arg_on_return (may be null). A first run
/// enters the entry with (arg_on_initialize, arg_on_run_to); a suspended fiber resumes from its
/// switch call, which receives arg_on_run_to.
PS4_API int32_t sceFiberRun(void* fiber, uint64_t arg_on_run_to, uint64_t* arg_on_return);
/// From a fiber: suspends it and continues `fiber` (same argument rules as sceFiberRun). When
/// the calling fiber is resumed later, the call returns and *arg_on_run (may be null) holds
/// the argument of the call that resumed it.
PS4_API int32_t sceFiberSwitch(void* fiber, uint64_t arg_on_run_to, uint64_t* arg_on_run);
/// The running fiber's handle. Throws on a null output or when called outside a fiber.
PS4_API int32_t sceFiberGetSelf(void** fiber);
/// From a fiber: suspends it and returns to the thread that ran the fiber chain (its
/// sceFiberRun returns with arg_on_return). When resumed, *arg_on_run holds the new argument.
PS4_API int32_t sceFiberReturnToThread(uint64_t arg_on_return, uint64_t* arg_on_run);

}  // namespace ps4::libSceFiber

PS4_DECLARE_NID_TABLE(libSceFiber);
