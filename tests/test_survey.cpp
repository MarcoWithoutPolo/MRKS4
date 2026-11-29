// Tests for survey mode (ps4/survey.h, docs/survey.md): off, PS4_UNIMPLEMENTED behaves exactly
// as AGENTS.md §2 says; on, a stub reached through ps4::guest_call (or an unresolved import's
// stub) returns a failure value and is counted.
//
// Run with TEST_SURVEY_DIE=1 (and PS4RL_SURVEY=1) it is a death test instead: a real error
// must still abort in survey mode (tests/CMakeLists.txt).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "ps4/common.hpp"
#include "ps4/guest_watch.h"
#include "ps4/libkernel.h"
#include "ps4/libkernel_runtime.h"
#include "ps4/survey.h"
#include "test_framework.hpp"

namespace survey = ps4::libkernel::survey;

namespace {

enum class TestEnum : std::int32_t { A = 0 };
struct TestStruct {
    int x;
};

std::int32_t impl_i32() { PS4_UNIMPLEMENTED("libTest", "sceTestI32", "TESTNID0001"); }
std::int64_t impl_i64() { PS4_UNIMPLEMENTED("libTest", "sceTestI64", "TESTNID0002"); }
std::uint32_t impl_u32() { PS4_UNIMPLEMENTED("libTest", "sceTestU32", "TESTNID0003"); }
void* impl_ptr() { PS4_UNIMPLEMENTED("libTest", "sceTestPtr", "TESTNID0004"); }
void impl_void() { PS4_UNIMPLEMENTED("libTest", "sceTestVoid", "TESTNID0005"); }
bool impl_bool() { PS4_UNIMPLEMENTED("libTest", "sceTestBool", "TESTNID0006"); }
TestEnum impl_enum() { PS4_UNIMPLEMENTED("libTest", "sceTestEnum", "TESTNID0007"); }
double impl_double() { PS4_UNIMPLEMENTED("libTest", "sceTestDouble", "TESTNID0008"); }
std::int32_t impl_outer(int) { return impl_i32() + 1; }  // implemented, but needs a stub
std::int32_t impl_boom() { throw std::runtime_error("boom"); }

// Guest entry points, shaped like the libraries' ones.
std::int32_t PS4_SYSV_ABI entry_i32() { return ps4::guest_call<&impl_i32>("sceTestI32"); }
std::int64_t PS4_SYSV_ABI entry_i64() { return ps4::guest_call<&impl_i64>("sceTestI64"); }
std::uint32_t PS4_SYSV_ABI entry_u32() { return ps4::guest_call<&impl_u32>("sceTestU32"); }
void* PS4_SYSV_ABI entry_ptr() { return ps4::guest_call<&impl_ptr>("sceTestPtr"); }
void PS4_SYSV_ABI entry_void() { ps4::guest_call<&impl_void>("sceTestVoid"); }
bool PS4_SYSV_ABI entry_bool() { return ps4::guest_call<&impl_bool>("sceTestBool"); }
TestEnum PS4_SYSV_ABI entry_enum() { return ps4::guest_call<&impl_enum>("sceTestEnum"); }
double PS4_SYSV_ABI entry_double() { return ps4::guest_call<&impl_double>("sceTestDouble"); }
std::int32_t PS4_SYSV_ABI entry_outer(int a) { return ps4::guest_call<&impl_outer>("sceTestOuter", a); }
std::int32_t PS4_SYSV_ABI entry_boom() { return ps4::guest_call<&impl_boom>("sceTestBoom"); }

constexpr const char* kKeyI32 = "libTest::sceTestI32 (TESTNID0001)";

void set_env(const char* name, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

}  // namespace

static_assert(ps4::kSurveyFailure < 0, "survey failure value is negative");
static_assert((static_cast<std::uint32_t>(ps4::kSurveyFailure) & 0xFF000000u) != 0x80000000u,
              "survey failure value must not look like an SCE error code");
static_assert(ps4::kSurveyCanFail<std::int32_t> && ps4::kSurveyCanFail<void*> &&
              ps4::kSurveyCanFail<void> && ps4::kSurveyCanFail<TestEnum>);
static_assert(!ps4::kSurveyCanFail<TestStruct>, "no failure value can be made up for a struct");

TEST_CASE(survey_off_unimplemented_throws_plain_runtime_error) {
    survey::set_enabled(false);
    bool threw = false;
    try {
        impl_i32();
    } catch (const ps4::SurveyUnimplemented&) {
        CHECK(false);  // survey-only exception type while survey mode is off
    } catch (const std::runtime_error& e) {
        threw = true;
        CHECK_EQ(std::string(e.what()), std::string("UNIMPLEMENTED: ") + kKeyI32);
    }
    CHECK(threw);
}

TEST_CASE(survey_off_records_nothing) {
    survey::set_enabled(false);
    survey::reset();
    CHECK(!survey::enabled());
    CHECK_EQ(ps4_survey_enabled(), 0);
    try {
        impl_i64();
    } catch (const std::runtime_error&) {
    }
    CHECK_EQ(survey::distinct(), std::size_t{0});
}

TEST_CASE(survey_on_native_api_still_throws_same_message) {
    survey::set_enabled(true);
    bool threw = false;
    try {
        impl_i32();
    } catch (const ps4::SurveyUnimplemented& e) {  // still a std::runtime_error
        threw = true;
        CHECK_EQ(std::string(e.what()), std::string("UNIMPLEMENTED: ") + kKeyI32);
        CHECK_EQ(std::string(e.library), std::string("libTest"));
        CHECK_EQ(std::string(e.function), std::string("sceTestI32"));
        CHECK_EQ(std::string(e.nid), std::string("TESTNID0001"));
    }
    CHECK(threw);
    survey::set_enabled(false);
}

TEST_CASE(survey_on_guest_entry_returns_failure_value_and_counts) {
    survey::set_enabled(true);
    survey::reset();
    CHECK_EQ(entry_i32(), static_cast<std::int32_t>(0xBAD5BAD5u));
    CHECK_EQ(entry_i32(), ps4::kSurveyFailure);
    CHECK_EQ(entry_i64(), static_cast<std::int64_t>(0xFFFFFFFFBAD5BAD5ull));  // sign-extended
    CHECK_EQ(entry_u32(), 0xBAD5BAD5u);
    CHECK(entry_ptr() == nullptr);
    entry_void();
    CHECK_EQ(entry_bool(), false);
    CHECK(entry_enum() == static_cast<TestEnum>(ps4::kSurveyFailure));
    CHECK_EQ(entry_double(), -1.0);
    CHECK_EQ(survey::hits(kKeyI32), std::uint64_t{2});
    CHECK_EQ(survey::hits("libTest::sceTestI64 (TESTNID0002)"), std::uint64_t{1});
    CHECK_EQ(survey::hits("libTest::sceTestVoid (TESTNID0005)"), std::uint64_t{1});
    CHECK_EQ(survey::hits("libTest::sceTestDouble (TESTNID0008)"), std::uint64_t{1});
    CHECK_EQ(survey::hits("libTest::sceNeverCalled (TESTNID0009)"), std::uint64_t{0});
    CHECK_EQ(survey::distinct(), std::size_t{8});
    survey::set_enabled(false);
}

TEST_CASE(survey_on_stub_inside_implemented_function_is_recorded_via_its_entry) {
    survey::set_enabled(true);
    survey::reset();
    // The outer function fails as a whole; the stub it needed is what gets recorded.
    CHECK_EQ(entry_outer(5), ps4::kSurveyFailure);
    CHECK_EQ(survey::hits(kKeyI32), std::uint64_t{1});
    CHECK(survey::summary("test").find(std::string(kKeyI32) + "  via sceTestOuter") != std::string::npos);
    survey::set_enabled(false);
}

TEST_CASE(survey_on_unresolved_import_returns_sign_extended_failure) {
    survey::set_enabled(true);
    survey::reset();
    const char* what = "libSceNoNativeLib::nid_AAAAAAAAAAA (AAAAAAAAAAA)";
    // Called with the System V ABI, as the relinker's stub does.
    CHECK_EQ(ps4_unresolved_import(what), static_cast<std::int64_t>(0xFFFFFFFFBAD5BAD5ull));
    CHECK_EQ(ps4_unresolved_import(what), std::int64_t{ps4::kSurveyFailure});
    CHECK_EQ(survey::hits(what), std::uint64_t{2});
    CHECK(survey::summary("test").find(std::string(what) + "  [unresolved import]") != std::string::npos);
    survey::set_enabled(false);
}

TEST_CASE(survey_summary_orders_by_first_seen_and_by_hits_and_warns) {
    survey::set_enabled(true);
    survey::reset();
    entry_ptr();
    entry_i32();
    entry_i32();
    entry_i32();
    const std::string s = survey::summary("unit test");
    const std::string ptr = "libTest::sceTestPtr (TESTNID0004)";
    CHECK(s.find("unit test") != std::string::npos);
    CHECK(s.find("UNRELIABLE PAST THE FIRST ENTRY") != std::string::npos);
    CHECK(s.find("2 function(s), 4 call(s) let through") != std::string::npos);
    const auto first_seen = s.find("in first-seen order:");
    const auto by_hits = s.find("by hits:");
    CHECK(first_seen != std::string::npos && by_hits != std::string::npos && first_seen < by_hits);
    // first-seen: the pointer stub (once) before the int stub (three times) ...
    CHECK(s.find(ptr, first_seen) < s.find(kKeyI32, first_seen));
    // ... by hits: the other way round, with the counts.
    CHECK(s.find(kKeyI32, by_hits) < s.find(ptr, by_hits));
    CHECK(s.find("          3      2  " + std::string(kKeyI32)) != std::string::npos);
    survey::set_enabled(false);
}

TEST_CASE(survey_summary_without_hits_says_so) {
    survey::reset();
    CHECK(survey::summary("x").find("no unimplemented function or unresolved import was called") !=
          std::string::npos);
}

TEST_CASE(survey_write_summary_writes_the_file) {
    survey::set_enabled(true);
    survey::reset();
    const auto path = std::filesystem::temp_directory_path() / "ps4rl_test_survey_summary.txt";
    std::filesystem::remove(path);
    set_env("PS4RL_SURVEY_FILE", path.string());
    CHECK_EQ(survey::summary_path(), path.string());
    entry_i32();
    ps4_survey_flush("flushed by the test");
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    CHECK(text.str().find("flushed by the test") != std::string::npos);
    CHECK(text.str().find(kKeyI32) != std::string::npos);
    CHECK(!std::filesystem::exists(path.string() + ".tmp"));
    in.close();
    std::filesystem::remove(path);
    set_env("PS4RL_SURVEY_FILE", "");
    CHECK_EQ(survey::summary_path(), std::string("ps4rl_survey.txt"));
    survey::set_enabled(false);
}

TEST_CASE(survey_crash_writes_summary_once_then_only_for_new_calls) {
    survey::set_enabled(true);
    survey::reset();
    const auto path = std::filesystem::temp_directory_path() / "ps4rl_test_survey_crash.txt";
    std::filesystem::remove(path);
    set_env("PS4RL_SURVEY_FILE", path.string());
    auto read = [&] {
        std::ifstream in(path);
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    };
    entry_i32();
    const auto writes = survey::crash_writes();
    CHECK(survey::crash(0xC0000005u, 0x1234));  // a simulated access violation
    const std::string first = read();
    CHECK(first.find("crash: 0xC0000005 at 0x1234") != std::string::npos);
    CHECK(first.find(kKeyI32) != std::string::npos);
    CHECK(first.find("UNRELIABLE PAST THE FIRST ENTRY") != std::string::npos);
    // Nothing new since: a second fault (one something else then handles) writes nothing.
    CHECK(!survey::crash(0xC0000005u, 0x5678));
    CHECK(read().find("at 0x5678") == std::string::npos);
    // New calls since: the next crash writes again.
    entry_ptr();
    CHECK(survey::crash(0xC000001Du, 0x9ABC));
    CHECK(read().find("crash: 0xC000001D at 0x9ABC") != std::string::npos);
    CHECK_EQ(survey::crash_writes(), writes + 2);
    std::filesystem::remove(path);
    set_env("PS4RL_SURVEY_FILE", "");
    survey::set_enabled(false);
}

TEST_CASE(survey_off_crash_writes_nothing) {
    survey::set_enabled(false);
    survey::reset();
    const auto writes = survey::crash_writes();
    CHECK(!survey::crash(0xC0000005u, 0x1234));
    CHECK_EQ(survey::crash_writes(), writes);
}

#if defined(_WIN32)
TEST_CASE(survey_crash_handler_leaves_guest_watch_faults_to_guest_watch) {
    namespace gw = ps4::libkernel::guest_watch;
    namespace kernel = ps4::libkernel;
    survey::set_enabled(true);
    survey::reset();
    void* p = nullptr;
    CHECK_EQ(kernel::sceKernelMapNamedFlexibleMemory(&p, 0x20000, kernel::kProtCpuRead | kernel::kProtCpuWrite,
                                                     0, "survey"),
             PS4_OK);
    auto* bytes = static_cast<volatile std::uint8_t*>(p);
    const auto a = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p));
    std::uint64_t g = 0;
    // guest_watch's handler first (registered by watch), then the survey hook (always last).
    CHECK(gw::watch(a, a + 0x100, &g));
    CHECK(survey::install_crash_handler());
    const auto writes = survey::crash_writes();
    bytes[0x10] = 7;  // faults; guest_watch records it and the write goes through
    CHECK_EQ(bytes[0x10], std::uint8_t{7});
    CHECK(gw::written_since(a, a + 0x100, g));
    // Watched again after the survey hook is in: still guest_watch's.
    CHECK(gw::watch(a + 0x10000, a + 0x10100, &g));
    bytes[0x10010] = 9;
    CHECK_EQ(bytes[0x10010], std::uint8_t{9});
    CHECK(gw::written_since(a + 0x10000, a + 0x10100, g));
    CHECK_EQ(survey::crash_writes(), writes);  // the survey hook never treated them as crashes
    CHECK_EQ(kernel::sceKernelMunmap(p, 0x20000), PS4_OK);
    survey::set_enabled(false);
}
#endif

int main() {
    if (const char* die = std::getenv("TEST_SURVEY_DIE"); die != nullptr && *die != '\0') {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        survey::start();  // as ps4_start does: banner, exit/crash hooks
        entry_i32();      // one call let through, so the summary has something to show
        if (std::string(die) == "crash") {
            std::printf("survey %s; crashing with an access violation...\n", survey::enabled() ? "on" : "off");
            volatile std::uintptr_t address = 0x10;
            *reinterpret_cast<volatile int*>(address) = 1;
            std::printf("NOT_ABORTED after the access violation\n");  // reaching here is a failure
            return 0;
        }
        std::printf("survey %s; calling an entry that throws a real error...\n",
                    survey::enabled() ? "on" : "off");
        const int rc = entry_boom();
        std::printf("NOT_ABORTED rc=%d\n", rc);  // reaching here is a failure
        return 0;
    }
    return tf::run_all();
}
