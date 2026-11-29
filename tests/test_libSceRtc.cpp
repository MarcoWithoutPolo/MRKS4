// Tests for libSceRtc (AGENTS.md §4): native API ps4::libSceRtc::* and its NID table.

#include <cstdlib>
#include <cstring>
#include <string>

#include "ps4/libSceRtc.h"
#include "test_framework.hpp"

namespace rtc = ps4::libSceRtc;

namespace {
rtc::DateTime date(uint16_t y, uint16_t mo, uint16_t d, uint16_t h = 0, uint16_t mi = 0, uint16_t s = 0,
                   uint32_t us = 0) {
    return rtc::DateTime{y, mo, d, h, mi, s, us};
}
}  // namespace

TEST_CASE(sceRtcGetTick_and_sceRtcSetTick_count_microseconds_from_year_1) {
    CHECK_EQ(rtc::sceRtcGetTickResolution(), 1000000u);  // sceRtcGetTickResolution
    rtc::Tick t{};
    const rtc::DateTime first = date(1, 1, 1);
    CHECK_EQ(rtc::sceRtcGetTick(&first, &t), PS4_OK);  // sceRtcGetTick
    CHECK_EQ(t.tick, uint64_t{0});
    const rtc::DateTime unix0 = date(1970, 1, 1);
    CHECK_EQ(rtc::sceRtcGetTick(&unix0, &t), PS4_OK);
    CHECK_EQ(t.tick, rtc::kUnixEpochTick);
    // Round trip, as Bloodborne checks with a 16-byte memcmp.
    const rtc::DateTime leap_day = date(2024, 2, 29, 23, 59, 58, 999999);
    CHECK_EQ(rtc::sceRtcGetTick(&leap_day, &t), PS4_OK);
    rtc::DateTime back{};
    CHECK_EQ(rtc::sceRtcSetTick(&back, &t), PS4_OK);  // sceRtcSetTick
    CHECK(std::memcmp(&back, &leap_day, sizeof back) == 0);
    t.tick += 1000001;  // 1.000001 s later: midnight, into March
    CHECK_EQ(rtc::sceRtcSetTick(&back, &t), PS4_OK);
    CHECK(back.month == 3 && back.day == 1 && back.hour == 0 && back.microsecond == 0);

    rtc::DateTime bad = date(2023, 2, 29);
    CHECK_EQ(rtc::sceRtcGetTick(&bad, &t), rtc::kErrorInvalidDay);
    bad = date(0, 1, 1);
    CHECK_EQ(rtc::sceRtcGetTick(&bad, &t), rtc::kErrorInvalidYear);
    bad = date(2000, 13, 1);
    CHECK_EQ(rtc::sceRtcGetTick(&bad, &t), rtc::kErrorInvalidMonth);
    bad = date(2000, 1, 1, 24);
    CHECK_EQ(rtc::sceRtcGetTick(&bad, &t), rtc::kErrorInvalidHour);
    bad = date(2000, 1, 1, 0, 60);
    CHECK_EQ(rtc::sceRtcGetTick(&bad, &t), rtc::kErrorInvalidMinute);
    bad = date(2000, 1, 1, 0, 0, 60);
    CHECK_EQ(rtc::sceRtcGetTick(&bad, &t), rtc::kErrorInvalidSecond);
    bad = date(2000, 1, 1, 0, 0, 0, 1000000);
    CHECK_EQ(rtc::sceRtcGetTick(&bad, &t), rtc::kErrorInvalidMicrosecond);
    CHECK_EQ(rtc::sceRtcGetTick(nullptr, &t), rtc::kErrorInvalidPointer);
    const rtc::DateTime last = date(9999, 12, 31, 23, 59, 59, 999999);
    CHECK_EQ(rtc::sceRtcGetTick(&last, &t), PS4_OK);
    t.tick += 1;
    CHECK_EQ(rtc::sceRtcSetTick(&back, &t), rtc::kErrorInvalidValue);
}

TEST_CASE(sceRtcSetTime_t_and_sceRtcGetDayOfWeek) {
    rtc::DateTime d{};
    CHECK_EQ(rtc::sceRtcSetTime_t(&d, 0), PS4_OK);  // sceRtcSetTime_t
    CHECK(d.year == 1970 && d.month == 1 && d.day == 1 && d.hour == 0);
    CHECK_EQ(rtc::sceRtcSetTime_t(&d, 1795999500), PS4_OK);  // a 64-bit time_t past 2038... and before
    CHECK(d.year == 2026 && d.month == 11 && d.day == 30 && d.hour == 0 && d.minute == 45);
    CHECK_EQ(rtc::sceRtcSetTime_t(&d, 4102444800), PS4_OK);  // 2100-01-01: past the 32-bit range
    CHECK(d.year == 2100 && d.month == 1 && d.day == 1);
    CHECK_EQ(rtc::sceRtcSetTime_t(nullptr, 0), rtc::kErrorInvalidPointer);
    // 0 = Monday (PSP SDK numbering): 2026-11-30 is a Monday, 0001-01-01 too, 2026-11-29 a Sunday.
    CHECK_EQ(rtc::sceRtcGetDayOfWeek(2026, 11, 30), 0);  // sceRtcGetDayOfWeek
    CHECK_EQ(rtc::sceRtcGetDayOfWeek(1, 1, 1), 0);
    CHECK_EQ(rtc::sceRtcGetDayOfWeek(2026, 11, 29), 6);
    CHECK_EQ(rtc::sceRtcGetDayOfWeek(2000, 2, 30), rtc::kErrorInvalidDay);
}

TEST_CASE(current_clock_and_local_time_follow_the_host) {
    rtc::Tick now{}, net{};
    CHECK_EQ(rtc::sceRtcGetCurrentTick(&now), PS4_OK);  // sceRtcGetCurrentTick
    CHECK_EQ(rtc::sceRtcGetCurrentNetworkTick(&net), PS4_OK);  // sceRtcGetCurrentNetworkTick
    CHECK(now.tick > rtc::kUnixEpochTick && net.tick >= now.tick && net.tick - now.tick < 5000000);
    CHECK_EQ(rtc::sceRtcGetCurrentTick(nullptr), rtc::kErrorInvalidPointer);

    rtc::DateTime utc{};
    CHECK_EQ(rtc::sceRtcGetCurrentClock(&utc, 0), PS4_OK);  // sceRtcGetCurrentClock (God of War: UTC)
    rtc::Tick t{};
    CHECK_EQ(rtc::sceRtcGetTick(&utc, &t), PS4_OK);
    CHECK(t.tick >= now.tick && t.tick - now.tick < 5000000);
    rtc::DateTime east{};
    CHECK_EQ(rtc::sceRtcGetCurrentClock(&east, 90), PS4_OK);  // 90 minutes east
    rtc::Tick te{};
    CHECK_EQ(rtc::sceRtcGetTick(&east, &te), PS4_OK);
    CHECK(te.tick - t.tick >= uint64_t{5400} * 1000000 && te.tick - t.tick < uint64_t{5405} * 1000000);

    // Local time is UTC plus the host's offset at that moment, and converts back.
    rtc::DateTime local{};
    CHECK_EQ(rtc::sceRtcGetCurrentClockLocalTime(&local), PS4_OK);  // sceRtcGetCurrentClockLocalTime
    rtc::Tick tl{};
    CHECK_EQ(rtc::sceRtcGetTick(&local, &tl), PS4_OK);
    const int64_t offset = rtc::local_offset_seconds(now.tick);
    const int64_t diff = static_cast<int64_t>(tl.tick) - static_cast<int64_t>(now.tick) - offset * 1000000;
    CHECK(diff >= 0 && diff < 5000000);
    const rtc::DateTime mid = date(2026, 7, 15, 12, 30, 0, 250);  // away from daylight-saving switches
    rtc::Tick u{}, l{}, u2{};
    CHECK_EQ(rtc::sceRtcGetTick(&mid, &u), PS4_OK);
    CHECK_EQ(rtc::sceRtcConvertUtcToLocalTime(&u, &l), PS4_OK);  // sceRtcConvertUtcToLocalTime
    CHECK_EQ(static_cast<int64_t>(l.tick) - static_cast<int64_t>(u.tick), rtc::local_offset_seconds(u.tick) * 1000000);
    CHECK_EQ(rtc::sceRtcConvertLocalTimeToUtc(&l, &u2), PS4_OK);  // sceRtcConvertLocalTimeToUtc
    CHECK_EQ(u2.tick, u.tick);
    CHECK_EQ(rtc::sceRtcConvertUtcToLocalTime(nullptr, &l), rtc::kErrorInvalidPointer);
    CHECK_EQ(rtc::sceRtcConvertLocalTimeToUtc(&l, nullptr), rtc::kErrorInvalidPointer);
}

TEST_CASE(sceRtcFormatRFC2822LocalTime_writes_an_http_date) {
    const rtc::DateTime d = date(2026, 11, 30, 12, 0, 5);
    rtc::Tick u{};
    CHECK_EQ(rtc::sceRtcGetTick(&d, &u), PS4_OK);
    char buf[64];
    std::memset(buf, 'x', sizeof buf);
    CHECK_EQ(rtc::sceRtcFormatRFC2822LocalTime(buf, &u), PS4_OK);  // sceRtcFormatRFC2822LocalTime
    const std::string s(buf);
    CHECK_EQ(s.size(), std::size_t{31});
    CHECK_EQ(buf[31], '\0');
    CHECK_EQ(buf[32], 'x');  // nothing written past the 32 bytes
    // "Mon, 30 Nov 2026 HH:MM:SS +HHMM" in the host's zone; the time and offset agree.
    const int64_t off = rtc::local_offset_seconds(u.tick);
    rtc::Tick l{};
    CHECK_EQ(rtc::sceRtcConvertUtcToLocalTime(&u, &l), PS4_OK);
    rtc::DateTime ld{};
    CHECK_EQ(rtc::sceRtcSetTick(&ld, &l), PS4_OK);
    char expect[40];
    static const char* kDays[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    const int64_t mag = off < 0 ? -off : off;
    std::snprintf(expect, sizeof expect, "%s, %02u Nov 2026 %02u:%02u:05 %c%02lld%02lld",
                  kDays[rtc::sceRtcGetDayOfWeek(ld.year, ld.month, ld.day)], unsigned{ld.day}, unsigned{ld.hour},
                  unsigned{ld.minute}, off < 0 ? '-' : '+', static_cast<long long>(mag / 3600),
                  static_cast<long long>(mag / 60 % 60));
    CHECK_EQ(s, std::string(expect));
    CHECK_EQ(rtc::sceRtcFormatRFC2822LocalTime(buf, nullptr), PS4_OK);  // Bloodborne: NULL = now
    CHECK_EQ(std::strlen(buf), std::size_t{31});
    CHECK_EQ(rtc::sceRtcFormatRFC2822LocalTime(nullptr, &u), rtc::kErrorInvalidPointer);
}

TEST_CASE(rtc_nid_table_lists_every_function) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceRtc_nid_table(&count);
    CHECK(table != nullptr);
    CHECK_EQ(count, std::size_t{37});  // libSceRtc NIDs in dynlib.xml
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) {
        CHECK_EQ(std::strlen(table[i].nid), std::size_t{11});
        if (table[i].implemented) ++implemented;
    }
    CHECK_EQ(implemented, 12);
}

int main() { return tf::run_all(); }
