// Tests for libScePlayGo (AGENTS.md §4): native API ps4::libScePlayGo::*.

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>

#include "ps4/libScePlayGo.h"
#include "ps4/libkernel.h"
#include "test_framework.hpp"

namespace pg = ps4::libScePlayGo;

namespace {
const ps4::NidEntry* find_entry(const char* name) {
    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libScePlayGo_nid_table(&count);
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strcmp(table[i].name, name) == 0) return &table[i];
    }
    return nullptr;
}
}  // namespace

TEST_CASE(scePlayGo_reports_a_fully_installed_title) {
    const auto app0 = std::filesystem::temp_directory_path() / "ps4rl_playgo_app0";
    std::filesystem::create_directories(app0);
    std::FILE* f = std::fopen((app0 / "data.bin").string().c_str(), "wb");
    std::fputs("0123456789", f);
    std::fclose(f);
    ps4::libkernel::mount("/app0", app0, true);

    uint32_t handle = 0;
    CHECK_THROWS_WITH(pg::scePlayGoOpen(&handle, nullptr), "before scePlayGoInitialize");
    const pg::InitParams params{nullptr, 0x200000, 0};
    CHECK_EQ(pg::scePlayGoInitialize(&params), PS4_OK);  // scePlayGoInitialize
    CHECK_EQ(pg::scePlayGoInitialize(&params), PS4_OK);  // again: harmless
    CHECK_EQ(pg::scePlayGoOpen(&handle, nullptr), PS4_OK);  // scePlayGoOpen
    CHECK_EQ(handle, pg::kHandle);

    const uint16_t ids[3] = {0, 1, 7};
    int8_t loci[3] = {0, 0, 0};
    CHECK_EQ(pg::scePlayGoGetLocus(handle, ids, 3, loci), PS4_OK);  // scePlayGoGetLocus
    for (int8_t l : loci) CHECK_EQ(int{l}, int{pg::kLocusLocalFast});

    pg::Progress progress{};
    CHECK_EQ(pg::scePlayGoGetProgress(handle, ids, 3, &progress), PS4_OK);  // scePlayGoGetProgress
    CHECK_EQ(progress.total_size, uint64_t{10});
    CHECK_EQ(progress.progress_size, progress.total_size);
    int64_t eta = -1;
    CHECK_EQ(pg::scePlayGoGetEta(handle, ids, 3, &eta), PS4_OK);  // scePlayGoGetEta
    CHECK_EQ(eta, int64_t{0});
    int32_t speed = -1;
    CHECK_EQ(pg::scePlayGoGetInstallSpeed(handle, &speed), PS4_OK);  // scePlayGoGetInstallSpeed
    CHECK_EQ(speed, pg::kInstallSpeedFull);
    CHECK_THROWS_WITH(pg::scePlayGoGetInstallSpeed(handle, nullptr), "null output");

    const pg::ToDo todo[1] = {{7, 0, 0}};
    CHECK_EQ(pg::scePlayGoSetToDoList(handle, todo, 1), PS4_OK);  // scePlayGoSetToDoList
    pg::ToDo out[4];
    uint32_t entries = 99;
    CHECK_EQ(pg::scePlayGoGetToDoList(handle, out, 4, &entries), PS4_OK);  // scePlayGoGetToDoList
    CHECK_EQ(entries, 0u);
    uint64_t mask = 0;
    CHECK_EQ(pg::scePlayGoGetLanguageMask(handle, &mask), PS4_OK);  // scePlayGoGetLanguageMask
    CHECK_EQ(mask, pg::kAllLanguages);  // before any set: every language
    CHECK_EQ(pg::scePlayGoSetLanguageMask(handle, 0x3), PS4_OK);  // scePlayGoSetLanguageMask
    CHECK_EQ(pg::language_mask(), uint64_t{0x3});
    CHECK_EQ(pg::scePlayGoGetLanguageMask(handle, &mask), PS4_OK);
    CHECK_EQ(mask, uint64_t{0x3});
    CHECK_THROWS_WITH(pg::scePlayGoGetLanguageMask(handle, nullptr), "null output");

    CHECK_THROWS_WITH(pg::scePlayGoGetLocus(5, ids, 3, loci), "is not open");
    CHECK_EQ(pg::scePlayGoClose(handle), PS4_OK);  // scePlayGoClose
    CHECK_THROWS_WITH(pg::scePlayGoClose(handle), "is not open");
    CHECK_EQ(pg::scePlayGoTerminate(), PS4_OK);  // scePlayGoTerminate

    for (const char* n : {"scePlayGoInitialize", "scePlayGoTerminate", "scePlayGoOpen", "scePlayGoClose",
                          "scePlayGoGetLocus", "scePlayGoGetProgress", "scePlayGoGetEta", "scePlayGoSetToDoList",
                          "scePlayGoGetToDoList", "scePlayGoSetLanguageMask", "scePlayGoGetInstallSpeed",
                          "scePlayGoGetLanguageMask"}) {
        const ps4::NidEntry* e = find_entry(n);
        CHECK(e != nullptr && e->implemented);
    }
    ps4::libkernel::unmount_all();
    std::error_code ec;
    std::filesystem::remove_all(app0, ec);
}

int main() { return tf::run_all(); }
