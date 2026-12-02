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

/// SceSystemServiceStatus: the leading fields titles read: the number of pending system
/// events, then flag bytes (system UI overlaid, in background, CPU mode, live streaming, out of
/// VR play area). Titles pass a zeroed buffer (136 bytes in the test title); only these leading
/// fields are written.
struct SystemServiceStatus {
    int32_t event_count;
    uint8_t system_ui_overlaid;
    uint8_t in_background;
    uint8_t cpu_mode7_cpu_normal;
    uint8_t live_streaming_on_air;
    uint8_t out_of_vr_play_area;
};
/// No system events ever arrive (no system UI, home button or suspend on a PC), so the event
/// count is 0 and every flag is false. Throws for a NULL output.
PS4_API int32_t sceSystemServiceGetStatus(SystemServiceStatus* status);

/// SCE_SYSTEM_SERVICE_ERROR_PARAMETER / _NO_EVENT. Not in reference/ or the psdevwiki table;
/// numbers from GPCS4 (github.com/Inori/GPCS4, SceModules/SceSystemService/
/// sce_systemservice_error.h: -2136932349 and -2136932348), per the owner's rule for
/// undocumented constants.
inline constexpr int32_t kErrorParameter = static_cast<int32_t>(0x80A10003u);
inline constexpr int32_t kErrorNoEvent = static_cast<int32_t>(0x80A10004u);
/// sceSystemServiceReceiveEvent(SceSystemServiceEvent*): takes the next pending system event.
/// The system never posts one to a relinked title (no system UI, no PS button, no content
/// launch; sceSystemServiceGetStatus reports 0 pending), so the answer is always
/// kErrorNoEvent and the event is left as it is. NULL: kErrorParameter. The event's layout
/// is not needed for that and is not modelled.
PS4_API int32_t sceSystemServiceReceiveEvent(void* event);

/// Ends the boot splash screen the system shows until the title is ready. The window shows
/// no splash (it opens black), so this records that the title asked; splash_hidden() reports it.
PS4_API int32_t sceSystemServiceHideSplashScreen();
PS4_API bool splash_hidden();

/// The HDR tone-mapping calibration of the display: three luminance values in nits (12 bytes;
/// the order of the two peak values is not documented in our references, so they are kept
/// equal). The window is an SDR output and nobody calibrates it, so the answer is the
/// uncalibrated profile: 250 nits peak, 0 nits black (the values God of War itself assumes
/// when no calibration is available). Throws for a NULL output.
struct HdrToneMapLuminance {
    float peak_a;
    float peak_b;
    float min;
};
static_assert(sizeof(HdrToneMapLuminance) == 12);
inline constexpr float kUncalibratedPeakNits = 250.0f;
inline constexpr float kUncalibratedMinNits = 0.0f;
PS4_API int32_t sceSystemServiceGetHdrToneMapLuminance(HdrToneMapLuminance* luminance);

}  // namespace ps4::libSceSystemService

PS4_DECLARE_NID_TABLE(libSceSystemService);
