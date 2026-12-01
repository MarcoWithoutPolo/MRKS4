// Tests for libSceSystemService (AGENTS.md §4): native API ps4::libSceSystemService::*.

#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceSystemService.h"
#include "test_framework.hpp"

namespace ss = ps4::libSceSystemService;

TEST_CASE(sceSystemServiceParamGetInt_reports_the_console_profile) {
    int32_t v = -1;
    CHECK_EQ(ss::sceSystemServiceParamGetInt(ss::kParamLang, &v), PS4_OK);
    CHECK_EQ(v, 1);  // English (US)
    CHECK_EQ(ss::sceSystemServiceParamGetInt(ss::kParamDateFormat, &v), PS4_OK);
    CHECK_EQ(v, 2);  // MM/DD/YYYY
    CHECK_EQ(ss::sceSystemServiceParamGetInt(ss::kParamTimeFormat, &v), PS4_OK);
    CHECK_EQ(v, 0);  // 12-hour
    CHECK_EQ(ss::sceSystemServiceParamGetInt(ss::kParamGameParentalLevel, &v), PS4_OK);
    CHECK_EQ(v, 0);  // off
    CHECK_EQ(ss::sceSystemServiceParamGetInt(ss::kParamEnterButtonAssign, &v), PS4_OK);
    CHECK_EQ(v, 1);  // cross
    CHECK_THROWS_WITH(ss::sceSystemServiceParamGetInt(ss::kParamTimeZone, &v), "not modelled yet");
    CHECK_THROWS_WITH(ss::sceSystemServiceParamGetInt(ss::kParamSystemName, &v), "not an integer setting");
    CHECK_THROWS_WITH(ss::sceSystemServiceParamGetInt(ss::kParamLang, nullptr), "null value");
}

TEST_CASE(sceSystemServiceParamGetString_returns_the_system_name) {
    char buf[16] = {};
    CHECK_EQ(ss::sceSystemServiceParamGetString(ss::kParamSystemName, buf, sizeof buf), PS4_OK);
    CHECK_EQ(std::string(buf), std::string("PS4"));
    char tiny[3] = {};
    CHECK_THROWS_WITH(ss::sceSystemServiceParamGetString(ss::kParamSystemName, tiny, sizeof tiny), "too small");
    CHECK_THROWS_WITH(ss::sceSystemServiceParamGetString(ss::kParamLang, buf, sizeof buf), "not a string setting");

    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceSystemService_nid_table(&count);
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (table[i].implemented && (std::strcmp(table[i].nid, "fZo48un7LK4") == 0 ||
                                     std::strcmp(table[i].nid, "SsC-m-S9JTA") == 0)) {
            ++implemented;
        }
    }
    CHECK_EQ(implemented, 2);
}

TEST_CASE(sceSystemServiceGetDisplaySafeAreaInfo_is_the_whole_window) {
    float buf[4] = {0.5f, 7.0f, 7.0f, 7.0f};
    auto* info = reinterpret_cast<ss::DisplaySafeAreaInfo*>(buf);
    CHECK_EQ(ss::sceSystemServiceGetDisplaySafeAreaInfo(info), PS4_OK);
    CHECK(buf[0] == 1.0f);   // no overscan in a PC window
    CHECK(buf[1] == 7.0f);   // nothing past the documented-by-use float is touched
    CHECK_THROWS_WITH(ss::sceSystemServiceGetDisplaySafeAreaInfo(nullptr), "null info");
}

TEST_CASE(sceSystemServiceGetStatus_reports_no_events) {
    unsigned char buf[136];
    std::memset(buf, 0xAB, sizeof buf);
    auto* st = reinterpret_cast<ss::SystemServiceStatus*>(buf);
    CHECK_EQ(ss::sceSystemServiceGetStatus(st), PS4_OK);  // sceSystemServiceGetStatus
    CHECK_EQ(st->event_count, 0);
    for (int i = 4; i < 9; ++i) CHECK_EQ(int{buf[i]}, 0);  // every flag false
    CHECK_THROWS_WITH(ss::sceSystemServiceGetStatus(nullptr), "null status");
}

TEST_CASE(sceSystemServiceHideSplashScreen_is_recorded) {
    CHECK(!ss::splash_hidden());
    CHECK_EQ(ss::sceSystemServiceHideSplashScreen(), PS4_OK);  // sceSystemServiceHideSplashScreen
    CHECK(ss::splash_hidden());
}

TEST_CASE(sceSystemServiceGetHdrToneMapLuminance_is_uncalibrated) {
    ss::HdrToneMapLuminance l{-1.0f, -1.0f, -1.0f};
    CHECK_EQ(ss::sceSystemServiceGetHdrToneMapLuminance(&l), PS4_OK);  // sceSystemServiceGetHdrToneMapLuminance
    CHECK(l.peak_a == 250.0f && l.peak_b == 250.0f && l.min == 0.0f);
    CHECK_THROWS_WITH(ss::sceSystemServiceGetHdrToneMapLuminance(nullptr), "null output");
}

TEST_CASE(sceSystemServiceReceiveEvent_has_no_event_to_give) {
    namespace ss = ps4::libSceSystemService;
    unsigned char event[64];
    std::memset(event, 0xAB, sizeof event);
    CHECK_EQ(ss::sceSystemServiceReceiveEvent(event), ss::kErrorNoEvent);
    CHECK_EQ(event[0], 0xAB);  // untouched
    CHECK_EQ(ss::sceSystemServiceReceiveEvent(nullptr), ss::kErrorParameter);
    CHECK_EQ(static_cast<uint32_t>(ss::kErrorNoEvent), 0x80A10004u);
}

int main() { return tf::run_all(); }
