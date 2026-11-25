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

}  // namespace ps4::libSceDiscMap

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceDiscMapIsRequestOnHDD(const char* path, uint64_t offset, uint64_t size,
                                                      int32_t* on_hdd) {
    return ps4::guest_call<&ps4::libSceDiscMap::sceDiscMapIsRequestOnHDD>("sceDiscMapIsRequestOnHDD", path, offset,
                                                                         size, on_hdd);
}
PS4_REGISTER_NID("lbQKqsERhtE", "sceDiscMapIsRequestOnHDD", sceDiscMapIsRequestOnHDD);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceDiscMap)
