// Tests for libSceSaveData (AGENTS.md §4): native API ps4::libSceSaveData::*.

#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "ps4/libSceAppContentUtil.h"
#include "ps4/libSceSaveData.h"
#include "ps4/libkernel.h"
#include "test_framework.hpp"

namespace sd = ps4::libSceSaveData;

TEST_CASE(sceSaveDataInitialize3_and_sceSaveDataTerminate) {
    CHECK(!sd::initialized());
    CHECK_EQ(sd::sceSaveDataTerminate(), sd::kErrorNotInitialized);
    CHECK_EQ(sd::sceSaveDataInitialize3(nullptr), PS4_OK);
    CHECK(sd::initialized());
    CHECK_THROWS_WITH(sd::sceSaveDataInitialize3(nullptr), "already initialized");
    CHECK_EQ(sd::sceSaveDataTerminate(), PS4_OK);
    CHECK(!sd::initialized());
    CHECK_EQ(sd::sceSaveDataInitialize(nullptr), PS4_OK);  // sceSaveDataInitialize: Bloodborne's older form
    CHECK(sd::initialized());
    CHECK_THROWS_WITH(sd::sceSaveDataInitialize3(nullptr), "already initialized");  // one service
    CHECK_EQ(sd::sceSaveDataTerminate(), PS4_OK);
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceSaveData_nid_table(&count);
    int implemented = 0;
    for (std::size_t i = 0; i < count; ++i) implemented += table[i].implemented ? 1 : 0;
    CHECK_EQ(implemented, 10);  // Initialize, Initialize3, Terminate, Mount, DirNameSearch, Mount2, Umount, Delete, SaveIcon, SetParam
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

TEST_CASE(sceSaveDataMount2_sceSaveDataUmount_sceSaveDataDelete) {
    namespace fs = std::filesystem;
    namespace kernel = ps4::libkernel;
    const fs::path root = fs::temp_directory_path() / "ps4rl_savedata_mount_test";
    fs::remove_all(root);
    sd::set_save_root(root);
    CHECK_EQ(sd::sceSaveDataInitialize3(nullptr), PS4_OK);

    // The test title's first launch: no save yet, mount it read/write with CREATE.
    sd::DirName name{};
    std::strcpy(name.data, "SAVEDATA00");
    sd::Mount2 m{};
    m.user_id = 1;
    m.dir_name = &name;
    m.blocks = 96;
    m.mount_mode = sd::kMountModeReadWrite | sd::kMountModeCreate;
    sd::MountResult res{};
    CHECK_EQ(sd::sceSaveDataMount2(&m, &res), PS4_OK);  // sceSaveDataMount2
    CHECK_EQ(std::string(res.mount_point.data), std::string("/savedata0"));
    CHECK_EQ(res.required_blocks, 0u);
    CHECK(fs::is_directory(root / "1" / "SAVEDATA00"));
    const int32_t fd = kernel::sceKernelOpen("/savedata0/game.sav", kernel::kOpenCreate | kernel::kOpenReadWrite, 0666);
    CHECK(fd >= 3);
    CHECK_EQ(kernel::sceKernelClose(fd), PS4_OK);
    CHECK(fs::exists(root / "1" / "SAVEDATA00" / "game.sav"));
    CHECK_THROWS_WITH(sd::sceSaveDataMount2(&m, &res), "already mounted");
    char png[8] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1a', '\n'};
    sd::Icon icon{};
    icon.buf = png;
    icon.buf_size = sizeof png;
    icon.data_size = sizeof png;
    CHECK_EQ(sd::sceSaveDataSaveIcon(&res.mount_point, &icon), PS4_OK);  // sceSaveDataSaveIcon
    CHECK_EQ(fs::file_size(sd::icon_path(root / "1" / "SAVEDATA00")), sizeof png);
    icon.data_size = sizeof png + 1;
    CHECK_THROWS_WITH(sd::sceSaveDataSaveIcon(&res.mount_point, &icon), "9 bytes in a 8-byte buffer");
    sd::Param param{};
    std::strcpy(param.title, "Chapter 1");
    std::strcpy(param.detail, "Day 3");
    param.user_param = 7;
    CHECK_EQ(sd::sceSaveDataSetParam(&res.mount_point, sd::kParamTypeAll, &param, sizeof param), PS4_OK);  // sceSaveDataSetParam
    const char sub_title[] = "Autosave";
    CHECK_EQ(sd::sceSaveDataSetParam(&res.mount_point, sd::kParamTypeSubTitle, sub_title, sizeof sub_title), PS4_OK);
    const uint32_t user_param = 9;
    CHECK_EQ(sd::sceSaveDataSetParam(&res.mount_point, sd::kParamTypeUserParam, &user_param, sizeof user_param), PS4_OK);
    {
        sd::Param stored{};
        std::ifstream in(sd::param_path(root / "1" / "SAVEDATA00"), std::ios::binary);
        in.read(reinterpret_cast<char*>(&stored), sizeof stored);
        CHECK(static_cast<bool>(in));
        CHECK_EQ(std::string(stored.title), std::string("Chapter 1"));
        CHECK_EQ(std::string(stored.sub_title), std::string("Autosave"));
        CHECK_EQ(std::string(stored.detail), std::string("Day 3"));
        CHECK_EQ(stored.user_param, 9u);
    }
    CHECK_THROWS_WITH(sd::sceSaveDataSetParam(&res.mount_point, 5, &user_param, sizeof user_param), "parameter type 5");
    CHECK_THROWS_WITH(sd::sceSaveDataSetParam(&res.mount_point, sd::kParamTypeTitle, "abc", 3), "not terminated");
    CHECK_THROWS_WITH(sd::sceSaveDataDelete(nullptr), "null argument");

    // A second save mounts at the next point; read-only mounts refuse writes.
    sd::DirName other{};
    std::strcpy(other.data, "OPTIONS");
    sd::Mount2 ro = m;
    ro.dir_name = &other;
    ro.mount_mode = sd::kMountModeReadOnly;
    CHECK_EQ(sd::sceSaveDataMount2(&ro, &res), sd::kErrorNotFound);  // what God of War checks for
    ro.mount_mode = sd::kMountModeReadOnly | sd::kMountModeCreate2;
    CHECK_EQ(sd::sceSaveDataMount2(&ro, &res), PS4_OK);
    CHECK_EQ(std::string(res.mount_point.data), std::string("/savedata1"));
    CHECK_EQ(sd::mounted_count(), 2);
    CHECK(kernel::sceKernelOpen("/savedata1/x", kernel::kOpenCreate | kernel::kOpenReadWrite, 0666) < 0);  // EROFS
    icon.data_size = sizeof png;
    CHECK_THROWS_WITH(sd::sceSaveDataSaveIcon(&res.mount_point, &icon), "read-only");
    CHECK_THROWS_WITH(sd::sceSaveDataSetParam(&res.mount_point, sd::kParamTypeUserParam, &user_param, 4), "read-only");
    CHECK_EQ(sd::sceSaveDataUmount(&res.mount_point), PS4_OK);  // sceSaveDataUmount
    CHECK_THROWS_WITH(sd::sceSaveDataSaveIcon(&res.mount_point, &icon), "not mounted");

    sd::MountPoint first{};
    std::strcpy(first.data, "/savedata0");
    sd::Delete del{};
    del.user_id = 1;
    del.dir_name = &name;
    CHECK_THROWS_WITH(sd::sceSaveDataDelete(&del), "is mounted");
    CHECK_EQ(sd::sceSaveDataUmount(&first), PS4_OK);
    CHECK_EQ(sd::mounted_count(), 0);
    CHECK_THROWS_WITH(sd::sceSaveDataUmount(&first), "not mounted");
    CHECK_THROWS_WITH(kernel::translate_path("/savedata0/game.sav"), "mount /savedata0");
    m.mount_mode = sd::kMountModeReadWrite | sd::kMountModeCreate;
    CHECK_EQ(sd::sceSaveDataMount2(&m, &res), sd::kErrorExists);
    CHECK_EQ(sd::sceSaveDataDelete(&del), PS4_OK);  // sceSaveDataDelete
    CHECK(!fs::exists(root / "1" / "SAVEDATA00"));
    CHECK_EQ(sd::sceSaveDataDelete(&del), sd::kErrorNotFound);

    // Destruct-off (Bloodborne: read-write | destruct-off) mounts like read-write.
    m.mount_mode = sd::kMountModeReadWrite | sd::kMountModeDestructOff;
    CHECK_EQ(sd::sceSaveDataMount2(&m, &res), sd::kErrorNotFound);
    m.mount_mode = sd::kMountModeReadWrite | sd::kMountModeCreate2 | sd::kMountModeDestructOff;
    CHECK_EQ(sd::sceSaveDataMount2(&m, &res), PS4_OK);
    CHECK_EQ(std::string(res.mount_point.data), std::string("/savedata0"));
    const int32_t written = kernel::sceKernelOpen("/savedata0/x", kernel::kOpenCreate | kernel::kOpenReadWrite, 0666);
    CHECK(written >= 0);
    if (written >= 0) kernel::sceKernelClose(written);
    CHECK_EQ(sd::sceSaveDataUmount(&res.mount_point), PS4_OK);
    CHECK_EQ(sd::sceSaveDataDelete(&del), PS4_OK);

    m.mount_mode = sd::kMountModeReadOnly | sd::kMountModeReadWrite;
    CHECK_THROWS_WITH(sd::sceSaveDataMount2(&m, &res), "mount mode 3");
    m.mount_mode = sd::kMountModeReadWrite | sd::kMountModeCopyIcon;
    CHECK_THROWS_WITH(sd::sceSaveDataMount2(&m, &res), "not modelled");
    std::strcpy(name.data, "../x");
    m.mount_mode = sd::kMountModeReadWrite;
    CHECK_THROWS_WITH(sd::sceSaveDataMount2(&m, &res), "not valid");

    CHECK_EQ(sd::sceSaveDataTerminate(), PS4_OK);
    sd::set_save_root({});
    fs::remove_all(root);
}

TEST_CASE(sceSaveDataMount2_refuses_a_17th_mount_with_MOUNT_FULL) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "ps4rl_savedata_full_test";
    fs::remove_all(root);
    sd::set_save_root(root);
    CHECK_EQ(sd::sceSaveDataInitialize3(nullptr), PS4_OK);
    sd::DirName names[sd::kMaxMounts + 1]{};
    sd::MountResult results[sd::kMaxMounts + 1]{};
    for (int i = 0; i <= sd::kMaxMounts; ++i) {
        std::snprintf(names[i].data, sizeof names[i].data, "SAVE%02d", i);
        sd::Mount2 m{};
        m.user_id = 1;
        m.dir_name = &names[i];
        m.mount_mode = sd::kMountModeReadWrite | sd::kMountModeCreate2;
        CHECK_EQ(sd::sceSaveDataMount2(&m, &results[i]), i < sd::kMaxMounts ? PS4_OK : sd::kErrorMountFull);
    }
    for (int i = 0; i < sd::kMaxMounts; ++i) CHECK_EQ(sd::sceSaveDataUmount(&results[i].mount_point), PS4_OK);
    CHECK_EQ(sd::sceSaveDataTerminate(), PS4_OK);
    sd::set_save_root({});
    fs::remove_all(root);
}

namespace {
/// A minimal param.sfo with TITLE_ID = `title` (the public PSF layout).
std::vector<uint8_t> title_sfo(const std::string& title) {
    namespace ac = ps4::libSceAppContentUtil;
    const std::string key = std::string("TITLE_ID") + '\0';
    std::vector<uint8_t> d(20 + 16, 0);
    const uint32_t key_table = static_cast<uint32_t>(d.size());
    d.insert(d.end(), key.begin(), key.end());
    while (d.size() % 4) d.push_back(0);
    const uint32_t data_table = static_cast<uint32_t>(d.size());
    d.insert(d.end(), title.begin(), title.end());
    d.insert(d.end(), {0, 0, 0});  // NUL + padding to 12
    auto put32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) d[at + i] = static_cast<uint8_t>(v >> (8 * i)); };
    std::memcpy(d.data(), "\0PSF", 4);
    put32(4, 0x101);
    put32(8, key_table);
    put32(12, data_table);
    put32(16, 1);
    d[22] = static_cast<uint8_t>(ac::kSfoString);
    d[23] = static_cast<uint8_t>(ac::kSfoString >> 8);
    put32(24, 10);
    put32(28, 12);
    return d;
}
}  // namespace

TEST_CASE(sceSaveDataMount_is_the_older_form_of_Mount2) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "ps4rl_savedata_old_mount";
    fs::remove_all(root);
    fs::create_directories(root / "app0" / "sce_sys");
    {
        const auto d = title_sfo("CUSA00207");
        std::ofstream(root / "app0" / "sce_sys" / "param.sfo", std::ios::binary)
            .write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
    }
    ps4::libkernel::mount("/app0", root / "app0", true);
    sd::set_save_root(root / "saves");
    CHECK_EQ(sd::sceSaveDataInitialize(nullptr), PS4_OK);

    // Bloodborne: its own title id, a fingerprint, read-only first; NOT_FOUND -> retry with CREATE.
    sd::DirName name{};
    std::strcpy(name.data, "SYSTEMDATA");
    char fingerprint[65] = {};
    std::memset(fingerprint, '0', 64);
    sd::Mount m{};
    m.user_id = 1;
    m.title_id = "CUSA00207";
    m.dir_name = &name;
    m.fingerprint = fingerprint;
    m.blocks = 96;
    m.mount_mode = sd::kMountModeReadOnly;
    sd::MountResult res{};
    CHECK_EQ(sd::sceSaveDataMount(&m, &res), sd::kErrorNotFound);  // sceSaveDataMount
    m.mount_mode = sd::kMountModeReadWrite | sd::kMountModeCreate;
    CHECK_EQ(sd::sceSaveDataMount(&m, &res), PS4_OK);
    CHECK_EQ(std::string(res.mount_point.data), std::string("/savedata0"));
    CHECK(fs::is_directory(root / "saves" / "1" / "SYSTEMDATA"));
    CHECK_EQ(sd::sceSaveDataUmount(&res.mount_point), PS4_OK);
    m.title_id = nullptr;  // NULL: this title
    m.mount_mode = sd::kMountModeReadOnly;
    CHECK_EQ(sd::sceSaveDataMount(&m, &res), PS4_OK);
    CHECK_EQ(sd::sceSaveDataUmount(&res.mount_point), PS4_OK);
    m.title_id = "CUSA99999";
    CHECK_THROWS_WITH(sd::sceSaveDataMount(&m, &res), "not modelled");
    CHECK_THROWS_WITH(sd::sceSaveDataMount(nullptr, &res), "null argument");

    CHECK_EQ(sd::sceSaveDataTerminate(), PS4_OK);
    sd::set_save_root({});
    ps4::libkernel::unmount_all();
    fs::remove_all(root);
}

int main() { return tf::run_all(); }
