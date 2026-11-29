// libSceAppContentUtil: hand-written functions. Generated stubs live in
// libSceAppContentUtil_stubs.gen.cpp.

#include "ps4/libSceAppContentUtil.h"

#include <atomic>
#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libkernel.h"

namespace {

std::atomic<bool> g_initialized{false};

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceAppContentUtil {

int32_t sceAppContentInitialize(const InitParam* init, BootParam* boot) {
    if (init == nullptr || boot == nullptr) {
        throw std::invalid_argument("sceAppContentInitialize: null init or boot parameter");
    }
    std::memset(boot, 0, sizeof *boot);  // attr 0: a normal boot (no special boot reason)
    g_initialized.store(true);
    return PS4_OK;
}

bool initialized() { return g_initialized.load(); }

int32_t sceAppContentGetAddcontInfoList(uint32_t /*service_label*/, void* /*list*/, uint32_t /*list_num*/,
                                        uint32_t* hit_num) {
    if (!g_initialized.load()) return kErrorNotInitialized;
    if (hit_num == nullptr) return kErrorParameter;
    *hit_num = 0;  // no add-on content is installed
    return PS4_OK;
}

int32_t sceAppContentAppParamGetInt(int32_t param_id, int32_t* value) {
    if (!g_initialized.load()) return kErrorNotInitialized;
    if (value == nullptr) return kErrorParameter;
    if (param_id == kAppParamSkuFlag) {
        *value = kSkuFlagFull;  // a complete dump of the full game
        return PS4_OK;
    }
    if (param_id < kAppParamUserDefined1 || param_id > kAppParamUserDefined4) return kErrorParameter;
    const ParamSfo sfo = read_param_sfo(libkernel::translate_path(kParamSfoPath));
    const auto it = sfo.integers.find("USER_DEFINED_PARAM_" + std::to_string(param_id));
    if (it == sfo.integers.end()) return kErrorNotFound;
    *value = static_cast<int32_t>(it->second);
    return PS4_OK;
}

}  // namespace ps4::libSceAppContentUtil

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAppContentInitialize(const ps4::libSceAppContentUtil::InitParam* init,
                                                     ps4::libSceAppContentUtil::BootParam* boot) {
    return ps4::guest_call<&ps4::libSceAppContentUtil::sceAppContentInitialize>("sceAppContentInitialize", init,
                                                                                boot);
}
PS4_REGISTER_NID("R9lA82OraNs", "sceAppContentInitialize", sceAppContentInitialize);

PS4_API int32_t PS4_SYSV_ABI sceAppContentAppParamGetInt(int32_t param_id, int32_t* value) {
    return ps4::guest_call<&ps4::libSceAppContentUtil::sceAppContentAppParamGetInt>("sceAppContentAppParamGetInt",
                                                                                    param_id, value);
}
PS4_REGISTER_NID("99b82IKXpH4", "sceAppContentAppParamGetInt", sceAppContentAppParamGetInt);

PS4_API int32_t PS4_SYSV_ABI sceAppContentGetAddcontInfoList(uint32_t service_label, void* list, uint32_t list_num,
                                                             uint32_t* hit_num) {
    return ps4::guest_call<&ps4::libSceAppContentUtil::sceAppContentGetAddcontInfoList>(
        "sceAppContentGetAddcontInfoList", service_label, list, list_num, hit_num);
}
PS4_REGISTER_NID("xnd8BJzAxmk", "sceAppContentGetAddcontInfoList", sceAppContentGetAddcontInfoList);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceAppContentUtil)
