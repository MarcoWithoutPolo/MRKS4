// Tests for libSceSaveData (AGENTS.md §4): native API ps4::libSceSaveData::*.

#include <chrono>
#include <cstring>
#include <stdexcept>

#include <filesystem>
#include <fstream>
#include <string>
#include "ps4/libSceSaveData.h"
#include "test_framework.hpp"

namespace sd = ps4::libSceSaveData;

TEST_CASE(sceSaveDataInitialize3_and_sceSaveDataTerminate) {
    CHECK(!sd::initialized());
    CHECK_THROWS_WITH(sd::sceSaveDataTerminate(), "without initialization");
    CHECK_EQ(sd::sceSaveDataInitialize3(nullptr), PS4_OK);
    CHECK(sd::initialized());
    CHECK_THROWS_WITH(sd::sceSaveDataInitialize3(nullptr), "already initialized");
    CHECK_EQ(sd::sceSaveDataTerminate(), PS4_OK);
    CHECK(!sd::initialized());
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceSaveData_nid_table(&count);
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) implemented += table[i].implemented ? 1 : 0;
    CHECK_EQ(implemented, 3);  // Initialize3, Terminate, DirNameSearch
}

TEST_CASE(sceSaveDataDirNameSearch_lists_save_directories) {
    namespace fs = std::filesystem;
    namespace sd = ps4::libSceSaveData;
    const fs::path root = fs::temp_directory_path() / "ps4rl_savedata_test";
    fs::remove_all(root);
    fs::create_directories(root / "1" / "SAVE1");
    fs::create_directories(root / "1" / "SAVE0");
    fs::create_directories(root / "1" / "OPTIONS");
    sd::set_save_root(root);
    CHECK_EQ(sd::sceSaveDataInitialize3(nullptr), PS4_OK);

    sd::DirName want{};
    std::strcpy(want.data, "SAVE1");
    sd::DirNameSearchCond cond{};
    cond.user_id = 1;
    cond.dir_name = &want;
    sd::DirName names[4] = {};
    sd::DirNameSearchResult res{};
    res.dir_names = names;
    res.dir_names_num = 1;
    CHECK_EQ(sd::sceSaveDataDirNameSearch(&cond, &res), PS4_OK);  // sceSaveDataDirNameSearch
    CHECK_EQ(res.hit_num, 1u);  // the test title's "does it exist?" query
    CHECK_EQ(std::string(names[0].data), std::string("SAVE1"));

    std::strcpy(want.data, "SAVE%");
    res.dir_names_num = 4;
    cond.order = sd::kSortOrderDescent;
    CHECK_EQ(sd::sceSaveDataDirNameSearch(&cond, &res), PS4_OK);
    CHECK_EQ(res.hit_num, 2u);
    CHECK_EQ(res.set_num, 2u);
    CHECK_EQ(std::string(names[0].data), std::string("SAVE1"));
    CHECK_EQ(std::string(names[1].data), std::string("SAVE0"));

    cond.dir_name = nullptr;
    cond.order = sd::kSortOrderAscent;
    res.dir_names_num = 2;
    CHECK_EQ(sd::sceSaveDataDirNameSearch(&cond, &res), PS4_OK);
    CHECK_EQ(res.hit_num, 3u);  // every save, though only 2 fit
    CHECK_EQ(res.set_num, 2u);
    CHECK_EQ(std::string(names[0].data), std::string("OPTIONS"));

    std::strcpy(want.data, "NONE");
    cond.dir_name = &want;
    CHECK_EQ(sd::sceSaveDataDirNameSearch(&cond, &res), PS4_OK);
    CHECK_EQ(res.hit_num, 0u);
    // Sort by modification time: make SAVE0 the newest.
    for (const char* dir : {"SAVE1", "OPTIONS", "SAVE0"}) std::ofstream(root / "1" / dir / "data.bin") << dir;
    fs::last_write_time(root / "1" / "SAVE1" / "data.bin", fs::file_time_type::clock::now() - std::chrono::hours(2));
    fs::last_write_time(root / "1" / "OPTIONS" / "data.bin", fs::file_time_type::clock::now() - std::chrono::hours(1));
    fs::last_write_time(root / "1" / "SAVE0" / "data.bin", fs::file_time_type::clock::now());
    cond.dir_name = nullptr;
    cond.key = sd::kSortKeyMtime;
    cond.order = sd::kSortOrderDescent;
    res.dir_names_num = 4;
    CHECK_EQ(sd::sceSaveDataDirNameSearch(&cond, &res), PS4_OK);
    CHECK_EQ(std::string(names[0].data), std::string("SAVE0"));  // newest first
    CHECK_EQ(std::string(names[2].data), std::string("SAVE1"));
    cond.key = 2;
    CHECK_THROWS_WITH(sd::sceSaveDataDirNameSearch(&cond, &res), "sort key 2");
    cond.dir_name = &want;
    cond.key = 0;
    cond.user_id = 2;
    CHECK_THROWS_WITH(sd::sceSaveDataDirNameSearch(&cond, &res), "not logged in");

    CHECK_EQ(sd::sceSaveDataTerminate(), PS4_OK);
    cond.user_id = 1;
    CHECK_THROWS_WITH(sd::sceSaveDataDirNameSearch(&cond, &res), "not initialized");
    sd::set_save_root({});
    fs::remove_all(root);
}

int main() { return tf::run_all(); }
