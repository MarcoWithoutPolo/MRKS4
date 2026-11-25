#pragma once
// libSceSystemService — clean-room native replacement (system settings, application status,
// system events).
//
// System settings come from a fixed console profile (below), not from the host: a title must
// see one of the PS4's own values, and these are the defaults of a US console. Parameter IDs
// and value tables are SCE_SYSTEM_SERVICE_PARAM_ID_* / SCE_SYSTEM_PARAM_* facts.

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceSystemService {

// SCE_SYSTEM_SERVICE_PARAM_ID_*
inline constexpr int32_t kParamLang = 1;
inline constexpr int32_t kParamDateFormat = 2;
inline constexpr int32_t kParamTimeFormat = 3;
inline constexpr int32_t kParamTimeZone = 4;
inline constexpr int32_t kParamSummertime = 5;
inline constexpr int32_t kParamSystemName = 6;
inline constexpr int32_t kParamGameParentalLevel = 7;
inline constexpr int32_t kParamEnterButtonAssign = 1000;

// The console profile a relinked title sees.
inline constexpr int32_t kLangEnglishUs = 1;          // SCE_SYSTEM_PARAM_LANG_ENGLISH_US
inline constexpr int32_t kDateFormatMmDdYyyy = 2;     // SCE_SYSTEM_PARAM_DATE_FORMAT_MMDDYYYY
inline constexpr int32_t kTimeFormat12Hour = 0;       // SCE_SYSTEM_PARAM_TIME_FORMAT_12HOUR
inline constexpr int32_t kParentalOff = 0;            // SCE_SYSTEM_PARAM_GAME_PARENTAL_OFF
inline constexpr int32_t kEnterButtonCross = 1;       // SCE_SYSTEM_PARAM_ENTER_BUTTON_ASSIGN_CROSS
inline constexpr const char* kSystemName = "PS4";

/// Integer system setting. Throws for string parameters, for the time zone / summer time
/// (their encoding is not documented in our references) and for unknown IDs.
PS4_API int32_t sceSystemServiceParamGetInt(int32_t param_id, int32_t* value);
/// String system setting (the system name). Throws for other IDs or a null buffer; a buffer
/// too small for the name and its NUL fails loudly too.
PS4_API int32_t sceSystemServiceParamGetString(int32_t param_id, char* buf, size_t size);

/// The display's safe area: the share of the picture guaranteed visible on a TV with overscan.
/// A relinked title shows in a PC window with no overscan, so the ratio is 1.0. Only the
/// leading float of the structure is written (the rest of its layout is not documented).
inline constexpr float kSafeAreaRatio = 1.0f;
struct DisplaySafeAreaInfo {
    float ratio;
};
PS4_API int32_t sceSystemServiceGetDisplaySafeAreaInfo(DisplaySafeAreaInfo* info);

}  // namespace ps4::libSceSystemService

PS4_DECLARE_NID_TABLE(libSceSystemService);
