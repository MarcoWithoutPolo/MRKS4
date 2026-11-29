// Tests for libSceAppContentUtil (AGENTS.md §4): native API ps4::libSceAppContentUtil::*.

#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/libSceAppContentUtil.h"
#include "ps4/libkernel.h"
#include "test_framework.hpp"

namespace ac = ps4::libSceAppContentUtil;

namespace {
const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceAppContentUtil_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}
}  // namespace

TEST_CASE(sceAppContentInitialize_reports_a_normal_boot) {
    CHECK(!ac::initialized());
    ac::InitParam init{};
    ac::BootParam boot;
    std::memset(&boot, 0xAB, sizeof boot);  // everything must be written
    CHECK_EQ(ac::sceAppContentInitialize(&init, &boot), PS4_OK);
    CHECK(ac::initialized());
    CHECK_EQ(boot.attr, 0u);
    const auto* bytes = reinterpret_cast<const unsigned char*>(&boot);
    bool all_zero = true;
    for (std::size_t i = 0; i < sizeof boot; ++i) all_zero = all_zero && bytes[i] == 0;
    CHECK(all_zero);
    CHECK_EQ(ac::sceAppContentInitialize(&init, &boot), PS4_OK);  // a second call is harmless

    CHECK_THROWS_WITH(ac::sceAppContentInitialize(nullptr, &boot), "null init or boot parameter");
    CHECK_THROWS_WITH(ac::sceAppContentInitialize(&init, nullptr), "null init or boot parameter");

    const ps4::NidEntry* e = find_entry("sceAppContentInitialize");
    CHECK(e != nullptr && e->implemented);
}

namespace {
/// A minimal PSF file: USER_DEFINED_PARAM_1 = 13 (u32), TITLE_ID = "CUSA00001" (string).
std::vector<uint8_t> make_sfo() {
    const std::string keys = std::string("USER_DEFINED_PARAM_1") + '\0' + "TITLE_ID" + '\0';
    std::vector<uint8_t> d(20 + 2 * 16, 0);
    const uint32_t key_table = static_cast<uint32_t>(d.size());
    d.insert(d.end(), keys.begin(), keys.end());
    while (d.size() % 4) d.push_back(0);
    const uint32_t data_table = static_cast<uint32_t>(d.size());
    const uint8_t num[4] = {13, 0, 0, 0};
    d.insert(d.end(), num, num + 4);
    const std::string title = "CUSA00001";
    d.insert(d.end(), title.begin(), title.end());
    d.insert(d.end(), {0, 0, 0});  // NUL + padding to 12
    auto put32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) d[at + i] = static_cast<uint8_t>(v >> (8 * i)); };
    auto put16 = [&](size_t at, uint16_t v) { d[at] = static_cast<uint8_t>(v); d[at + 1] = static_cast<uint8_t>(v >> 8); };
    std::memcpy(d.data(), "\0PSF", 4);
    put32(4, 0x101);
    put32(8, key_table);
    put32(12, data_table);
    put32(16, 2);
    put16(20 + 0, 0);                  put16(22, ac::kSfoInteger); put32(24, 4);  put32(28, 4);  put32(32, 0);
    put16(36 + 0, 21);                 put16(38, ac::kSfoString);  put32(40, 10); put32(44, 12); put32(48, 4);
    return d;
}
}  // namespace

TEST_CASE(param_sfo_reader_checks_every_offset) {
    const auto d = make_sfo();
    const ac::ParamSfo sfo = ac::parse_param_sfo(d);
    CHECK_EQ(sfo.integers.at("USER_DEFINED_PARAM_1"), 13u);
    CHECK_EQ(sfo.strings.at("TITLE_ID"), std::string("CUSA00001"));
    auto bad = d;
    bad[0] = 'X';
    CHECK_THROWS_WITH(ac::parse_param_sfo(bad), "not a PSF file");
    bad = d;
    bad[16] = 200;  // entry count beyond the file
    CHECK_THROWS_WITH(ac::parse_param_sfo(bad), "outside the file");
    bad = d;
    bad[48] = 0xF0;  // the string's data offset beyond the file
    CHECK_THROWS_WITH(ac::parse_param_sfo(bad), "outside the file");
    CHECK_THROWS_WITH(ac::parse_param_sfo(std::vector<uint8_t>(10, 0)), "not a PSF file");
}

TEST_CASE(sceAppContentAppParamGetInt_sku_flag_and_user_params) {
    namespace fs = std::filesystem;
    const fs::path app0 = fs::temp_directory_path() / "ps4rl_appcontent_app0";
    fs::remove_all(app0);
    fs::create_directories(app0 / "sce_sys");
    {
        const auto d = make_sfo();
        std::ofstream(app0 / "sce_sys" / "param.sfo", std::ios::binary)
            .write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
    }
    ps4::libkernel::mount("/app0", app0, true);
    ac::InitParam init{};
    ac::BootParam boot{};
    CHECK_EQ(ac::sceAppContentInitialize(&init, &boot), PS4_OK);

    int32_t v = -1;
    CHECK_EQ(ac::sceAppContentAppParamGetInt(ac::kAppParamSkuFlag, &v), PS4_OK);  // sceAppContentAppParamGetInt
    CHECK_EQ(v, ac::kSkuFlagFull);
    CHECK_EQ(ac::sceAppContentAppParamGetInt(1, &v), PS4_OK);  // Bloodborne declares 13 here
    CHECK_EQ(v, 13);
    v = -1;
    CHECK_EQ(ac::sceAppContentAppParamGetInt(2, &v), ac::kErrorNotFound);  // not declared
    CHECK_EQ(v, -1);
    CHECK_EQ(ac::sceAppContentAppParamGetInt(5, &v), ac::kErrorParameter);
    CHECK_EQ(ac::sceAppContentAppParamGetInt(-1, &v), ac::kErrorParameter);
    CHECK_EQ(ac::sceAppContentAppParamGetInt(0, nullptr), ac::kErrorParameter);
    const ps4::NidEntry* e = find_entry("sceAppContentAppParamGetInt");
    CHECK(e != nullptr && e->implemented);

    // No add-on content: zero hits, the list untouched.
    unsigned char list[64];
    for (auto& b : list) b = 0x5A;
    uint32_t hits = 99;
    CHECK_EQ(ac::sceAppContentGetAddcontInfoList(0, list, 4, &hits), PS4_OK);  // sceAppContentGetAddcontInfoList
    CHECK_EQ(hits, 0u);
    for (unsigned char b : list) CHECK_EQ(b, 0x5A);
    CHECK_EQ(ac::sceAppContentGetAddcontInfoList(0, nullptr, 0, &hits), PS4_OK);
    CHECK_EQ(ac::sceAppContentGetAddcontInfoList(0, list, 4, nullptr), ac::kErrorParameter);
    const ps4::NidEntry* d = find_entry("sceAppContentGetAddcontInfoList");
    CHECK(d != nullptr && d->implemented);
    ps4::libkernel::unmount_all();
    fs::remove_all(app0);
}

int main() { return tf::run_all(); }
