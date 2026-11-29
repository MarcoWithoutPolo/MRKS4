#pragma once
// libSceRtc — clean-room native replacement for the real-time clock (current date and time,
// ticks, time zones and date formatting).
//
// The clock is the host's: UTC from the system clock, local time from the host's time zone
// (Windows' own conversions, so daylight saving follows the date being converted).
//
// Sources:
//   * SceRtcDateTime (16 bytes: six u16 fields, then a u32 microsecond) and SceRtcTick (u64):
//     the reference headers name the fields; the widths, and that a tick is one microsecond,
//     are read from how Bloodborne and God of War use them (e.g. a 16-byte memcmp of two date
//     records; tick differences divided by 1 000 000 to get seconds).
//   * Epoch: tick 0 is 0001-01-01 00:00:00 UTC (inferred: the PSP / Vita RTC's documented
//     epoch, consistent with both titles; none of our references states it for the PS4).
//   * Day of the week: 0 = Monday ... 6 = Sunday, as the PSP SDK documents it (unverified for
//     the PS4; neither title reads the value back).
//   * Error codes: SCE_RTC_ERROR_* from psdevwiki's error-code table (docs/np_offline.md).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceRtc {

inline constexpr int32_t kErrorInvalidPointer = static_cast<int32_t>(0x80B50002u);
inline constexpr int32_t kErrorInvalidValue = static_cast<int32_t>(0x80B50003u);
inline constexpr int32_t kErrorInvalidYear = static_cast<int32_t>(0x80B50008u);
inline constexpr int32_t kErrorInvalidMonth = static_cast<int32_t>(0x80B50009u);
inline constexpr int32_t kErrorInvalidDay = static_cast<int32_t>(0x80B5000Au);
inline constexpr int32_t kErrorInvalidHour = static_cast<int32_t>(0x80B5000Bu);
inline constexpr int32_t kErrorInvalidMinute = static_cast<int32_t>(0x80B5000Cu);
inline constexpr int32_t kErrorInvalidSecond = static_cast<int32_t>(0x80B5000Du);
inline constexpr int32_t kErrorInvalidMicrosecond = static_cast<int32_t>(0x80B5000Eu);

struct DateTime {
    uint16_t year;    ///< 1..9999
    uint16_t month;   ///< 1..12
    uint16_t day;     ///< 1..days in the month
    uint16_t hour;    ///< 0..23
    uint16_t minute;  ///< 0..59
    uint16_t second;  ///< 0..59
    uint32_t microsecond;  ///< 0..999999
};
static_assert(sizeof(DateTime) == 16);

/// Microseconds since 0001-01-01 00:00:00 (UTC, or local time where a function says so).
struct Tick {
    uint64_t tick;
};
static_assert(sizeof(Tick) == 8);

inline constexpr uint32_t kTickResolution = 1000000;                 ///< ticks per second
inline constexpr uint64_t kUnixEpochTick = 62135596800ull * 1000000;  ///< 1970-01-01 00:00:00

/// Ticks per second (1 000 000).
PS4_API uint32_t sceRtcGetTickResolution();
/// The current UTC time as a tick. kErrorInvalidPointer for NULL.
PS4_API int32_t sceRtcGetCurrentTick(Tick* tick);
/// The network clock: the host's system clock (kept in step with network time by the host).
PS4_API int32_t sceRtcGetCurrentNetworkTick(Tick* tick);
/// The current time `time_zone_minutes` east of UTC (God of War passes 0: UTC).
PS4_API int32_t sceRtcGetCurrentClock(DateTime* time, int32_t time_zone_minutes);
/// The current local time.
PS4_API int32_t sceRtcGetCurrentClockLocalTime(DateTime* time);
/// UTC tick → local tick and back, with the offset in force at that moment.
/// kErrorInvalidPointer for NULL arguments, kErrorInvalidValue for ticks past 9999-12-31.
PS4_API int32_t sceRtcConvertUtcToLocalTime(const Tick* utc, Tick* local);
PS4_API int32_t sceRtcConvertLocalTimeToUtc(const Tick* local, Tick* utc);
/// Date record → tick. kErrorInvalid{Year,Month,Day,Hour,Minute,Second,Microsecond} for a field
/// out of range, kErrorInvalidPointer for NULL arguments.
PS4_API int32_t sceRtcGetTick(const DateTime* time, Tick* tick);
/// Tick → date record. kErrorInvalidValue for ticks past 9999-12-31 23:59:59.999999.
PS4_API int32_t sceRtcSetTick(DateTime* time, const Tick* tick);
/// Unix time (64-bit seconds since 1970-01-01 UTC) → date record. kErrorInvalidValue when it
/// falls outside years 1..9999.
PS4_API int32_t sceRtcSetTime_t(DateTime* time, int64_t unix_seconds);
/// 0 = Monday .. 6 = Sunday, or kErrorInvalid{Year,Month,Day} for a date that does not exist.
PS4_API int32_t sceRtcGetDayOfWeek(int32_t year, int32_t month, int32_t day);
/// Writes the local time of UTC tick `utc` (NULL: now, as Bloodborne passes) in RFC 2822 form,
/// "Mon, 30 Nov 2026 01:25:00 +0400": at most 32 bytes including the NUL.
PS4_API int32_t sceRtcFormatRFC2822LocalTime(char* buffer, const Tick* utc);

// ---- Helpers (tests) ----
/// Seconds east of UTC that the host's time zone is ahead at UTC tick `utc`.
PS4_API int64_t local_offset_seconds(uint64_t utc);

}  // namespace ps4::libSceRtc

PS4_DECLARE_NID_TABLE(libSceRtc);
