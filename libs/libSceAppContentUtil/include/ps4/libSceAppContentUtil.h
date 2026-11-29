#pragma once
// libSceAppContentUtil — clean-room native replacement for the app-content module (exports
// the library libSceAppContent): boot parameters, app params, temporary data and add-on
// content (DLC) of the running title.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceAppContentUtil {

/// Initialization parameters; titles pass zeros (32 bytes, layout taken from callers).
struct InitParam {
    uint8_t reserved[32];
};
static_assert(sizeof(InitParam) == 32);

/// Filled by sceAppContentInitialize (40 bytes, layout taken from callers).
struct BootParam {
    uint8_t reserved1[4];
    uint32_t attr;  ///< boot attribute flags; 0 = a normal boot
    uint8_t reserved2[32];
};
static_assert(sizeof(BootParam) == 40 && offsetof(BootParam, attr) == 4);

/// Starts the app-content service and reports how the title was booted (a normal boot:
/// attr 0). Calling it again is harmless and succeeds again. Throws on null arguments.
PS4_API int32_t sceAppContentInitialize(const InitParam* init, BootParam* boot);
/// True once sceAppContentInitialize succeeded (other functions require it).
PS4_API bool initialized();

// SCE_APP_CONTENT_ERROR_* (psdevwiki PS4 error table, see docs/np_offline.md for the source).
inline constexpr int32_t kErrorNotInitialized = static_cast<int32_t>(0x80D90001u);
inline constexpr int32_t kErrorParameter = static_cast<int32_t>(0x80D90002u);
inline constexpr int32_t kErrorNotFound = static_cast<int32_t>(0x80D90005u);

// App parameter ids and the SKU flag values. Source: the open-source GPCS4 project's
// sce_appcontentutil_types.h (only these numbers were taken, with the owner's approval; no
// other public source lists them): SKU_FLAG id 0, TRIAL 1, FULL 3. Ids 1..4 are the title's
// USER_DEFINED_PARAM_1..4 from its param.sfo.
inline constexpr int32_t kAppParamSkuFlag = 0;
inline constexpr int32_t kAppParamUserDefined1 = 1, kAppParamUserDefined4 = 4;
inline constexpr int32_t kSkuFlagTrial = 1, kSkuFlagFull = 3;
/// Guest path of the title's metadata.
inline constexpr const char* kParamSfoPath = "/app0/sce_sys/param.sfo";

/// An integer app parameter. The SKU flag is kSkuFlagFull: a relinked title runs from a
/// complete dump of the full game. User-defined parameters come from param.sfo
/// (USER_DEFINED_PARAM_<n>); one the title does not declare is kErrorNotFound. Other ids:
/// kErrorParameter; NULL value: kErrorParameter; before sceAppContentInitialize:
/// kErrorNotInitialized. A missing or broken param.sfo throws.
PS4_API int32_t sceAppContentAppParamGetInt(int32_t param_id, int32_t* value);

/// The add-on content (DLC) installed for `service_label`: none, since a relinked title runs
/// from its base dump. *hit_num = 0 and `list` is not touched (its record layout does not
/// matter here). kErrorParameter for a NULL hit_num; before sceAppContentInitialize:
/// kErrorNotInitialized.
PS4_API int32_t sceAppContentGetAddcontInfoList(uint32_t service_label, void* list, uint32_t list_num,
                                                uint32_t* hit_num);

/// param.sfo (the public PSF format): integer (format 0x0404) and string (0x0204) entries by
/// key. Every offset is bounds-checked (the file comes from the dump); bad files throw.
inline constexpr uint16_t kSfoBytes = 0x0004, kSfoString = 0x0204, kSfoInteger = 0x0404;
struct ParamSfo {
    std::map<std::string, uint32_t> integers;
    std::map<std::string, std::string> strings;
};
PS4_API ParamSfo parse_param_sfo(const std::vector<uint8_t>& bytes);
PS4_API ParamSfo read_param_sfo(const std::filesystem::path& file);

}  // namespace ps4::libSceAppContentUtil

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceAppContentInitialize(const ps4::libSceAppContentUtil::InitParam* init,
                                                     ps4::libSceAppContentUtil::BootParam* boot);
PS4_API int32_t PS4_SYSV_ABI sceAppContentAppParamGetInt(int32_t param_id, int32_t* value);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceAppContentUtil);
