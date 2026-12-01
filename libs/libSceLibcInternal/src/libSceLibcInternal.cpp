// libSceLibcInternal: hand-written functions. Generated stubs (if the NID databases list
// any) live in libSceLibcInternal_stubs.gen.cpp.

#include "ps4/libSceLibcInternal.h"

#include <stdexcept>
#include <string>

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceLibcInternal {

int32_t sceLibcHeapGetTraceInfo(HeapTraceInfo* info) {
    if (info == nullptr) throw std::invalid_argument("sceLibcHeapGetTraceInfo: null info");
    if (info->size < sizeof(HeapTraceInfo)) {
        throw std::invalid_argument("sceLibcHeapGetTraceInfo: info size " + std::to_string(info->size) +
                                    " is smaller than the 32-byte structure");
    }
    info->flags = 0;  // heap tracing is not available
    info->address0 = 0;
    info->address1 = 0;
    return PS4_OK;
}

}  // namespace ps4::libSceLibcInternal

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceLibcHeapGetTraceInfo(ps4::libSceLibcInternal::HeapTraceInfo* info) {
    return ps4::guest_call<&ps4::libSceLibcInternal::sceLibcHeapGetTraceInfo>("sceLibcHeapGetTraceInfo", info);
}
PS4_REGISTER_NID("NWtTN10cJzE", "sceLibcHeapGetTraceInfo", sceLibcHeapGetTraceInfo);

// ---- Data exports ----------------------------------------------------------------
/// `Need_sceLibcInternal`: a link-time marker. The SDK's stub libraries define one `Need_<lib>`
/// object per library so that referencing it pulls the library in; a title's libc imports it
/// and never reads it as anything but an address. It was bound to NULL until now, which a
/// read would turn into a crash; it is a zero-initialised object here.
PS4_API int64_t ps4_Need_sceLibcInternal = 0;
PS4_REGISTER_DATA("ZT4ODD2Ts9o", "Need_sceLibcInternal", ps4_Need_sceLibcInternal);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceLibcInternal)
