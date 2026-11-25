#pragma once
// libc — clean-room native replacement for the PS4 C library module (libc.prx / libc.sprx).
//
// Titles ship Sony's libc.prx in sce_module/; we never load it. Every NID it exports is
// implemented here against the host C runtime, or is a loud PS4_UNIMPLEMENTED stub.
// Non-sce names are exported as ps4_<name> so they never interpose the host's own libc.

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libc {

/// Process start-up hook called by the title's crt0 before main(): sets up the C
/// environment. A PS4 process has no environment variables, so the table becomes empty.
PS4_API void _init_env();
/// The guest-visible environment: a NULL-terminated array of "NAME=value" strings.
PS4_API char** environment();

/// A guest function called with the System V ABI (atexit handlers and other callbacks).
using GuestVoidFn = void(PS4_SYSV_ABI*)();

/// A guest destructor-style callback taking one argument (System V ABI).
using GuestArgFn = void(PS4_SYSV_ABI*)(void*);

/// Registers `fn` to run at normal process exit (last registered runs first).
/// Returns 0, or -1 for a null handler.
PS4_API int32_t atexit(GuestVoidFn fn);
/// __cxa_atexit (Itanium C++ ABI): registers `fn(arg)` for exit / __cxa_finalize(dso_handle),
/// in the same last-in-first-out order as atexit handlers. Returns 0, or -1 for a null fn.
/// (Named without the leading underscores: those identifiers are reserved in C++.)
PS4_API int32_t cxa_atexit(GuestArgFn fn, void* arg, void* dso_handle);
/// Runs and removes every handler registered with atexit / __cxa_atexit, most recent
/// first. Handlers registered while this runs are run too. Used by exit().
PS4_API void run_atexit_handlers();

/// Itanium C++ ABI guards for function-local statics (__cxa_guard_*). `guard` is the
/// compiler's 64-bit guard object; its first byte is non-zero once initialization is done
/// (guest code tests that byte inline before calling acquire).
/// acquire: 1 if the caller must run the initializer, 0 if it is already done. Blocks while
/// another thread initializes; throws if the same thread re-enters its own initializer.
PS4_API int32_t cxa_guard_acquire(uint64_t* guard);
/// The initializer finished: mark the guard done and wake waiting threads.
PS4_API void cxa_guard_release(uint64_t* guard);
/// The initializer threw: the guard returns to "not initialized"; a waiter may retry.
PS4_API void cxa_guard_abort(uint64_t* guard);

/// One 16-byte slot of a floating-point traits table (sized for the widest type).
template <typename T>
struct alignas(16) FloatSlot {
    T value;
};

/// Layout of the libc data exports _Flt / _Dbl: the <float.h> characteristics of one type.
/// Titles read these directly (e.g. epsilon at +0x20) through their GOT.
template <typename T>
struct FloatTraits {
    int32_t dig;         // +0x00  *_DIG
    int32_t mant_dig;    // +0x04  *_MANT_DIG
    int32_t max_10_exp;  // +0x08  *_MAX_10_EXP
    int32_t max_exp;     // +0x0C  *_MAX_EXP
    int32_t min_10_exp;  // +0x10  *_MIN_10_EXP
    int32_t min_exp;     // +0x14  *_MIN_EXP
    int32_t reserved[2];
    FloatSlot<T> epsilon;  // +0x20  *_EPSILON
    FloatSlot<T> max;      // +0x30  *_MAX
    FloatSlot<T> min;      // +0x40  *_MIN (smallest normalized value)
};
static_assert(sizeof(FloatTraits<float>) == 80 && sizeof(FloatTraits<double>) == 80);
static_assert(offsetof(FloatTraits<float>, min_10_exp) == 0x10);
static_assert(offsetof(FloatTraits<float>, epsilon) == 0x20 && offsetof(FloatTraits<double>, epsilon) == 0x20);
static_assert(offsetof(FloatTraits<float>, max) == 0x30 && offsetof(FloatTraits<double>, min) == 0x40);

}  // namespace ps4::libc

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API void PS4_SYSV_ABI ps4__init_env(void);
PS4_API int32_t PS4_SYSV_ABI ps4_atexit(ps4::libc::GuestVoidFn fn);
PS4_API int32_t PS4_SYSV_ABI ps4___cxa_atexit(ps4::libc::GuestArgFn fn, void* arg, void* dso_handle);
PS4_API int32_t PS4_SYSV_ABI ps4___cxa_guard_acquire(uint64_t* guard);
PS4_API void PS4_SYSV_ABI ps4___cxa_guard_release(uint64_t* guard);
PS4_API void PS4_SYSV_ABI ps4___cxa_guard_abort(uint64_t* guard);

// Data exports (read by the guest through its GOT).
PS4_API extern ps4::libc::FloatTraits<float> ps4__Flt;
PS4_API extern ps4::libc::FloatTraits<double> ps4__Dbl;

}  // extern "C"

PS4_DECLARE_NID_TABLE(libc);
