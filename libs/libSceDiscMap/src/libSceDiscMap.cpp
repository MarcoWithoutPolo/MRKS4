// libSceDiscMap: hand-written functions. Generated stubs (if any) live in libSceDiscMap_stubs.gen.cpp.

#include "ps4/libSceDiscMap.h"

#include <stdexcept>

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceDiscMap {

int32_t sceDiscMapIsRequestOnHDD(const char* path, uint64_t /*offset*/, uint64_t /*size*/, int32_t* on_hdd) {
    if (path == nullptr || on_hdd == nullptr) throw std::invalid_argument("sceDiscMapIsRequestOnHDD: null argument");
    *on_hdd = 1;  // fully installed, no disc
    return PS4_OK;
}

int32_t package_location(const char* path, uint32_t /*flags*/, uint64_t /*size*/, uint64_t* location, uint64_t* lba,
                         uint64_t* blocks) {
    if (path == nullptr || location == nullptr || lba == nullptr || blocks == nullptr) {
        throw std::invalid_argument("DiscMap package location (nid_fJgP+wqifno): null argument");
    }
    return kErrorNotSupported;  // host files have no package / block layout
}

}  // namespace ps4::libSceDiscMap

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceDiscMapIsRequestOnHDD(const char* path, uint64_t offset, uint64_t size,
                                                      int32_t* on_hdd) {
    return ps4::guest_call<&ps4::libSceDiscMap::sceDiscMapIsRequestOnHDD>("sceDiscMapIsRequestOnHDD", path, offset,
                                                                         size, on_hdd);
}
PS4_REGISTER_NID("lbQKqsERhtE", "sceDiscMapIsRequestOnHDD", sceDiscMapIsRequestOnHDD);

PS4_API int32_t PS4_SYSV_ABI ps4_nid_fJgP_Pwqifno(const char* path, uint32_t flags, uint64_t size, uint64_t* location,
                                                  uint64_t* lba, uint64_t* blocks) {
    return ps4::guest_call<&ps4::libSceDiscMap::package_location>("nid_fJgP+wqifno", path, flags, size, location, lba,
                                                                 blocks);
}
PS4_REGISTER_NID("fJgP+wqifno", "nid_fJgP+wqifno", ps4_nid_fJgP_Pwqifno);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceDiscMap)
