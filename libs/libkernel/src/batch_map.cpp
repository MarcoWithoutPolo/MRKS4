// libkernel: sceKernelBatchMap, several map / unmap operations in one call (see the header).
// Each entry goes through the single-mapping function it stands for, so the memory model
// (arena, reservations, host views) stays in memory.cpp.

#include <stdexcept>
#include <string>

#include "ps4/libkernel.h"

namespace ps4::libkernel {
namespace {

int32_t sce(int32_t err) { return static_cast<int32_t>(kSceKernelErrorBase | static_cast<uint32_t>(err)); }

int32_t run(const KernelBatchMapEntry& e) {
    switch (e.operation) {
        case kBatchMapOpMapDirect: {
            void* at = e.start;
            const int32_t r = sceKernelMapDirectMemory(&at, e.length, e.protection, kMapFlagFixed, e.offset, 0);
            if (r != PS4_OK) return r;
            return sceKernelMtypeprotect(e.start, e.length, e.type, e.protection);
        }
        case kBatchMapOpUnmap:
            return sceKernelMunmap(e.start, e.length);
        default:
            throw std::runtime_error("sceKernelBatchMap: operation " + std::to_string(e.operation) +
                                     " is not modelled yet");
    }
}

}  // namespace

int32_t sceKernelBatchMap(const KernelBatchMapEntry* entries, int32_t count, int32_t* processed) {
    if (processed != nullptr) *processed = 0;
    if (count < 0 || (entries == nullptr && count > 0)) return sce(kEINVAL);
    for (int32_t i = 0; i < count; ++i) {
        const int32_t r = run(entries[i]);
        if (r != PS4_OK) return r;
        if (processed != nullptr) *processed = i + 1;
    }
    return PS4_OK;
}

}  // namespace ps4::libkernel

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceKernelBatchMap(const ps4::libkernel::KernelBatchMapEntry* entries, int32_t count,
                                               int32_t* processed) {
    return ps4::guest_call<&ps4::libkernel::sceKernelBatchMap>("sceKernelBatchMap", entries, count, processed);
}
PS4_REGISTER_NID("2SKEx6bSq-4", "sceKernelBatchMap", sceKernelBatchMap);

}  // extern "C"
