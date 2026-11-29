// libSceRtc: hand-written functions. Generated stubs live in libSceRtc_stubs.gen.cpp.
//
// Calendar arithmetic is the proleptic Gregorian calendar counted in days from 0001-01-01
// (a Monday). Local time is the host's time zone at the instant being converted.

#include "ps4/libSceRtc.h"

#include <chrono>
#include <cstdio>
#include <ctime>

#if defined(_WIN32)
#  include <windows.h>
#endif

namespace {

namespace rtc = ps4::libSceRtc;

constexpr uint64_t kUsPerSecond = 1000000;
constexpr uint64_t kUsPerDay = 86400 * kUsPerSecond;

/// Days from 0001-01-01 to y-m-d (proleptic Gregorian; y >= 1).
int64_t days_from_civil(int64_t y, int64_t m, int64_t d) {
    y -= m <= 2 ? 1 : 0;
    const int64_t era = y / 400;
    const int64_t yoe = y - era * 400;                                      // 0..399
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;     // from March 1st
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;             // 0..146096
    return era * 146097 + doe - 306;  // 306: 0000-03-01 .. 0001-01-01
}

void civil_from_days(int64_t z, int64_t* y, int64_t* m, int64_t* d) {
    z += 306;
    const int64_t era = z / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = yoe + era * 400 + (*m <= 2 ? 1 : 0);
}

bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
int64_t days_in_month(int64_t y, int64_t m) {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && leap(y) ? 29 : kDays[m - 1];
}

const uint64_t kEndTick = static_cast<uint64_t>(days_from_civil(10000, 1, 1)) * kUsPerDay;  // 10000-01-01

/// Year / month / day validity, as GetTick and GetDayOfWeek report it.
int32_t check_date(int64_t y, int64_t m, int64_t d) {
    if (y < 1 || y > 9999) return rtc::kErrorInvalidYear;
    if (m < 1 || m > 12) return rtc::kErrorInvalidMonth;
    if (d < 1 || d > days_in_month(y, m)) return rtc::kErrorInvalidDay;
    return PS4_OK;
}

void to_date(uint64_t tick, rtc::DateTime* out) {
    int64_t y = 0, m = 0, d = 0;
    civil_from_days(static_cast<int64_t>(tick / kUsPerDay), &y, &m, &d);
    const uint64_t in_day = tick % kUsPerDay;
    out->year = static_cast<uint16_t>(y);
    out->month = static_cast<uint16_t>(m);
    out->day = static_cast<uint16_t>(d);
    out->hour = static_cast<uint16_t>(in_day / (3600 * kUsPerSecond));
    out->minute = static_cast<uint16_t>(in_day / (60 * kUsPerSecond) % 60);
    out->second = static_cast<uint16_t>(in_day / kUsPerSecond % 60);
    out->microsecond = static_cast<uint32_t>(in_day % kUsPerSecond);
}

uint64_t now_utc() {
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    return rtc::kUnixEpochTick + static_cast<uint64_t>(us);
}

#if defined(_WIN32)
const uint64_t kTick1601 = static_cast<uint64_t>(days_from_civil(1601, 1, 1)) * kUsPerDay;  // FILETIME 0

bool to_system_time(uint64_t tick, SYSTEMTIME* st) {
    if (tick < kTick1601) return false;
    const uint64_t ft100 = (tick - kTick1601) * 10;
    FILETIME ft{static_cast<DWORD>(ft100), static_cast<DWORD>(ft100 >> 32)};
    return FileTimeToSystemTime(&ft, st) != 0;
}
bool from_system_time(const SYSTEMTIME& st, uint64_t* tick) {
    FILETIME ft{};
    if (SystemTimeToFileTime(&st, &ft) == 0) return false;
    const uint64_t ft100 = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    *tick = kTick1601 + ft100 / 10;
    return true;
}
#endif

/// Local tick of UTC tick `utc` (sub-second part kept).
uint64_t utc_to_local(uint64_t utc) {
    const uint64_t whole = utc - utc % kUsPerSecond;
    return whole + static_cast<uint64_t>(rtc::local_offset_seconds(whole) * static_cast<int64_t>(kUsPerSecond)) +
           utc % kUsPerSecond;
}

uint64_t local_to_utc(uint64_t local) {
    const uint64_t whole = local - local % kUsPerSecond;
#if defined(_WIN32)
    SYSTEMTIME lt{}, st{};
    uint64_t utc = 0;
    if (to_system_time(whole, &lt) && TzSpecificLocalTimeToSystemTime(nullptr, &lt, &st) != 0 &&
        from_system_time(st, &utc)) {
        return utc + local % kUsPerSecond;
    }
#endif
    // The offset at the guessed UTC instant, refined once (a daylight-saving edge moves it).
    int64_t guess = static_cast<int64_t>(whole) - rtc::local_offset_seconds(whole) * static_cast<int64_t>(kUsPerSecond);
    guess = static_cast<int64_t>(whole) -
            rtc::local_offset_seconds(static_cast<uint64_t>(guess)) * static_cast<int64_t>(kUsPerSecond);
    return static_cast<uint64_t>(guess) + local % kUsPerSecond;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceRtc {

int64_t local_offset_seconds(uint64_t utc) {
#if defined(_WIN32)
    SYSTEMTIME st{}, lt{};
    uint64_t local = 0;
    if (!to_system_time(utc, &st)) utc = now_utc(), to_system_time(utc, &st);  // before 1601: today's offset
    if (SystemTimeToTzSpecificLocalTime(nullptr, &st, &lt) == 0 || !from_system_time(lt, &local)) return 0;
    uint64_t back = 0;
    from_system_time(st, &back);
    return (static_cast<int64_t>(local) - static_cast<int64_t>(back)) / static_cast<int64_t>(kUsPerSecond);
#else
    int64_t secs = (static_cast<int64_t>(utc) - static_cast<int64_t>(kUnixEpochTick)) / static_cast<int64_t>(kUsPerSecond);
    std::time_t t = static_cast<std::time_t>(secs);
    std::tm tm{};
    if (localtime_r(&t, &tm) == nullptr) return 0;
    return tm.tm_gmtoff;
#endif
}

uint32_t sceRtcGetTickResolution() { return kTickResolution; }

int32_t sceRtcGetCurrentTick(Tick* tick) {
    if (tick == nullptr) return kErrorInvalidPointer;
    tick->tick = now_utc();
    return PS4_OK;
}

int32_t sceRtcGetCurrentNetworkTick(Tick* tick) { return sceRtcGetCurrentTick(tick); }

int32_t sceRtcGetCurrentClock(DateTime* time, int32_t time_zone_minutes) {
    if (time == nullptr) return kErrorInvalidPointer;
    const int64_t t = static_cast<int64_t>(now_utc()) + int64_t{time_zone_minutes} * 60 * static_cast<int64_t>(kUsPerSecond);
    if (t < 0 || static_cast<uint64_t>(t) >= kEndTick) return kErrorInvalidValue;
    to_date(static_cast<uint64_t>(t), time);
    return PS4_OK;
}

int32_t sceRtcGetCurrentClockLocalTime(DateTime* time) {
    if (time == nullptr) return kErrorInvalidPointer;
    to_date(utc_to_local(now_utc()), time);
    return PS4_OK;
}

int32_t sceRtcConvertUtcToLocalTime(const Tick* utc, Tick* local) {
    if (utc == nullptr || local == nullptr) return kErrorInvalidPointer;
    if (utc->tick >= kEndTick) return kErrorInvalidValue;
    local->tick = utc_to_local(utc->tick);
    return PS4_OK;
}

int32_t sceRtcConvertLocalTimeToUtc(const Tick* local, Tick* utc) {
    if (local == nullptr || utc == nullptr) return kErrorInvalidPointer;
    if (local->tick >= kEndTick) return kErrorInvalidValue;
    utc->tick = local_to_utc(local->tick);
    return PS4_OK;
}

int32_t sceRtcGetTick(const DateTime* time, Tick* tick) {
    if (time == nullptr || tick == nullptr) return kErrorInvalidPointer;
    const int32_t date = check_date(time->year, time->month, time->day);
    if (date != PS4_OK) return date;
    if (time->hour > 23) return kErrorInvalidHour;
    if (time->minute > 59) return kErrorInvalidMinute;
    if (time->second > 59) return kErrorInvalidSecond;
    if (time->microsecond > 999999) return kErrorInvalidMicrosecond;
    tick->tick = static_cast<uint64_t>(days_from_civil(time->year, time->month, time->day)) * kUsPerDay +
                 (uint64_t{time->hour} * 3600 + uint64_t{time->minute} * 60 + time->second) * kUsPerSecond +
                 time->microsecond;
    return PS4_OK;
}

int32_t sceRtcSetTick(DateTime* time, const Tick* tick) {
    if (time == nullptr || tick == nullptr) return kErrorInvalidPointer;
    if (tick->tick >= kEndTick) return kErrorInvalidValue;
    to_date(tick->tick, time);
    return PS4_OK;
}

int32_t sceRtcSetTime_t(DateTime* time, int64_t unix_seconds) {
    if (time == nullptr) return kErrorInvalidPointer;
    const int64_t min = -static_cast<int64_t>(kUnixEpochTick / kUsPerSecond);
    const int64_t max = static_cast<int64_t>((kEndTick - kUnixEpochTick) / kUsPerSecond);
    if (unix_seconds < min || unix_seconds >= max) return kErrorInvalidValue;
    to_date(static_cast<uint64_t>(static_cast<int64_t>(kUnixEpochTick) + unix_seconds * static_cast<int64_t>(kUsPerSecond)),
            time);
    return PS4_OK;
}

int32_t sceRtcGetDayOfWeek(int32_t year, int32_t month, int32_t day) {
    const int32_t date = check_date(year, month, day);
    if (date != PS4_OK) return date;
    return static_cast<int32_t>(days_from_civil(year, month, day) % 7);  // 0001-01-01 was a Monday
}

int32_t sceRtcFormatRFC2822LocalTime(char* buffer, const Tick* utc) {
    if (buffer == nullptr) return kErrorInvalidPointer;
    const uint64_t at = utc != nullptr ? utc->tick : now_utc();
    if (at >= kEndTick) return kErrorInvalidValue;
    const uint64_t whole = at - at % kUsPerSecond;
    const int64_t offset = local_offset_seconds(whole);
    DateTime t{};
    to_date(utc_to_local(whole), &t);
    static constexpr const char* kDays[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    static constexpr const char* kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const int64_t mag = offset < 0 ? -offset : offset;
    std::snprintf(buffer, 32, "%s, %02u %s %04u %02u:%02u:%02u %c%02lld%02lld",
                  kDays[sceRtcGetDayOfWeek(t.year, t.month, t.day)], unsigned{t.day}, kMonths[t.month - 1],
                  unsigned{t.year}, unsigned{t.hour}, unsigned{t.minute}, unsigned{t.second}, offset < 0 ? '-' : '+',
                  static_cast<long long>(mag / 3600), static_cast<long long>(mag / 60 % 60));
    return PS4_OK;
}

}  // namespace ps4::libSceRtc

// ---- Guest entry points -------------------------------------------------------
namespace r = ps4::libSceRtc;

extern "C" {

PS4_API uint32_t PS4_SYSV_ABI sceRtcGetTickResolution(void) {
    return ps4::guest_call<&r::sceRtcGetTickResolution>("sceRtcGetTickResolution");
}
PS4_API int32_t PS4_SYSV_ABI sceRtcGetCurrentTick(r::Tick* tick) {
    return ps4::guest_call<&r::sceRtcGetCurrentTick>("sceRtcGetCurrentTick", tick);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcGetCurrentNetworkTick(r::Tick* tick) {
    return ps4::guest_call<&r::sceRtcGetCurrentNetworkTick>("sceRtcGetCurrentNetworkTick", tick);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcGetCurrentClock(r::DateTime* time, int32_t tz) {
    return ps4::guest_call<&r::sceRtcGetCurrentClock>("sceRtcGetCurrentClock", time, tz);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcGetCurrentClockLocalTime(r::DateTime* time) {
    return ps4::guest_call<&r::sceRtcGetCurrentClockLocalTime>("sceRtcGetCurrentClockLocalTime", time);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcConvertUtcToLocalTime(const r::Tick* utc, r::Tick* local) {
    return ps4::guest_call<&r::sceRtcConvertUtcToLocalTime>("sceRtcConvertUtcToLocalTime", utc, local);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcConvertLocalTimeToUtc(const r::Tick* local, r::Tick* utc) {
    return ps4::guest_call<&r::sceRtcConvertLocalTimeToUtc>("sceRtcConvertLocalTimeToUtc", local, utc);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcGetTick(const r::DateTime* time, r::Tick* tick) {
    return ps4::guest_call<&r::sceRtcGetTick>("sceRtcGetTick", time, tick);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcSetTick(r::DateTime* time, const r::Tick* tick) {
    return ps4::guest_call<&r::sceRtcSetTick>("sceRtcSetTick", time, tick);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcSetTime_t(r::DateTime* time, int64_t unix_seconds) {
    return ps4::guest_call<&r::sceRtcSetTime_t>("sceRtcSetTime_t", time, unix_seconds);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcGetDayOfWeek(int32_t year, int32_t month, int32_t day) {
    return ps4::guest_call<&r::sceRtcGetDayOfWeek>("sceRtcGetDayOfWeek", year, month, day);
}
PS4_API int32_t PS4_SYSV_ABI sceRtcFormatRFC2822LocalTime(char* buffer, const r::Tick* utc) {
    return ps4::guest_call<&r::sceRtcFormatRFC2822LocalTime>("sceRtcFormatRFC2822LocalTime", buffer, utc);
}

PS4_REGISTER_NID("jMNwqYr4R-k", "sceRtcGetTickResolution", sceRtcGetTickResolution);
PS4_REGISTER_NID("18B2NS1y9UU", "sceRtcGetCurrentTick", sceRtcGetCurrentTick);
PS4_REGISTER_NID("zO9UL3qIINQ", "sceRtcGetCurrentNetworkTick", sceRtcGetCurrentNetworkTick);
PS4_REGISTER_NID("8lfvnRMqwEM", "sceRtcGetCurrentClock", sceRtcGetCurrentClock);
PS4_REGISTER_NID("ZPD1YOKI+Kw", "sceRtcGetCurrentClockLocalTime", sceRtcGetCurrentClockLocalTime);
PS4_REGISTER_NID("M1TvFst-jrM", "sceRtcConvertUtcToLocalTime", sceRtcConvertUtcToLocalTime);
PS4_REGISTER_NID("8Yr143yEnRo", "sceRtcConvertLocalTimeToUtc", sceRtcConvertLocalTimeToUtc);
PS4_REGISTER_NID("8w-H19ip48I", "sceRtcGetTick", sceRtcGetTick);
PS4_REGISTER_NID("ueega6v3GUw", "sceRtcSetTick", sceRtcSetTick);
PS4_REGISTER_NID("bDEVVP4bTjQ", "sceRtcSetTime_t", sceRtcSetTime_t);
PS4_REGISTER_NID("CyIK-i4XdgQ", "sceRtcGetDayOfWeek", sceRtcGetDayOfWeek);
PS4_REGISTER_NID("AxHBk3eat04", "sceRtcFormatRFC2822LocalTime", sceRtcFormatRFC2822LocalTime);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceRtc)
