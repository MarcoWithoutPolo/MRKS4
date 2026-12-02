#pragma once
// libSceLibcInternal — clean-room native replacement for the system's internal C library
// module. Most of its NIDs are the same libc functions the title's own libc.prx exports; the
// relinker binds those to the bundled libc (PeEmitOptions::module_fallbacks). This library
// holds the rest: internal services the C library asks the system for.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceLibcInternal {

/// Heap-tracing configuration the C library asks for at start-up (32 bytes; layout taken
/// from the caller, which pre-fills size = 32 and version = 1).
struct HeapTraceInfo {
    uint64_t size;
    uint32_t version;
    uint32_t flags;      ///< non-zero: tracing is enabled
    uint64_t address0;  ///< tracing buffers (only meaningful with flags != 0)
    uint64_t address1;
};
static_assert(sizeof(HeapTraceInfo) == 32);

/// A retail process is not traced: flags and addresses become 0. Throws on a null pointer or
/// a size smaller than this structure. Returns PS4_OK.
PS4_API int32_t sceLibcHeapGetTraceInfo(HeapTraceInfo* info);

}  // namespace ps4::libSceLibcInternal

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceLibcHeapGetTraceInfo(ps4::libSceLibcInternal::HeapTraceInfo* info);

/// Need_sceLibcInternal: a link-time marker object (data export, zero).
PS4_API extern int64_t ps4_Need_sceLibcInternal;

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceLibcInternal);
