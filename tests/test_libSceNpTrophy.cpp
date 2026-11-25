// Tests for libSceNpTrophy (AGENTS.md §4): native API ps4::libSceNpTrophy::*.

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "ps4/libSceNpTrophy.h"
#include "ps4/libkernel.h"
#include "test_framework.hpp"

namespace tr = ps4::libSceNpTrophy;

TEST_CASE(sceNpTrophyCreateHandle_and_sceNpTrophyDestroyHandle) {
    int32_t a = 0, b = 0;
    CHECK_EQ(tr::sceNpTrophyCreateHandle(&a), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyCreateHandle(&b), PS4_OK);
    CHECK(a > 0);
    CHECK(b != a);
    CHECK_EQ(tr::sceNpTrophyDestroyHandle(a), PS4_OK);
    CHECK_THROWS_WITH(tr::sceNpTrophyDestroyHandle(a), "does not exist");
    CHECK_EQ(tr::sceNpTrophyDestroyHandle(b), PS4_OK);
    CHECK_THROWS_WITH(tr::sceNpTrophyCreateHandle(nullptr), "null handle");
}

TEST_CASE(sceNpTrophyCreateContext_and_sceNpTrophyDestroyContext) {
    int32_t ctx = 0;
    CHECK_EQ(tr::sceNpTrophyCreateContext(&ctx, 1, 0, 0), PS4_OK);  // the logged-in user, label 0
    CHECK(ctx > 0);
    int32_t again = 0;
    CHECK_THROWS_WITH(tr::sceNpTrophyCreateContext(&again, 1, 0, 0), "already has a context");
    int32_t other = 0;
    CHECK_EQ(tr::sceNpTrophyCreateContext(&other, 1, 1, 0), PS4_OK);  // another service label
    CHECK(other != ctx);
    CHECK_THROWS_WITH(tr::sceNpTrophyCreateContext(&again, 2, 0, 0), "not logged in");
    CHECK_THROWS_WITH(tr::sceNpTrophyCreateContext(&again, 1, 2, 4), "options");
    CHECK_THROWS_WITH(tr::sceNpTrophyCreateContext(nullptr, 1, 0, 0), "null context");
    CHECK_EQ(tr::sceNpTrophyDestroyContext(ctx), PS4_OK);
    CHECK_THROWS_WITH(tr::sceNpTrophyDestroyContext(ctx), "does not exist");
    CHECK_EQ(tr::sceNpTrophyCreateContext(&ctx, 1, 0, 0), PS4_OK);  // free again after destroy
    CHECK_EQ(tr::sceNpTrophyDestroyContext(ctx), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyDestroyContext(other), PS4_OK);
}

TEST_CASE(sceNpTrophyRegisterContext_without_a_trophy_pack_is_not_installed) {
    namespace fs = std::filesystem;
    const fs::path app0 = fs::temp_directory_path() / "ps4rl_trophy_app0";
    fs::remove_all(app0);
    fs::create_directories(app0 / "sce_sys");
    ps4::libkernel::mount("/app0", app0, true);

    int32_t ctx = 0, handle = 0;
    CHECK_EQ(tr::sceNpTrophyCreateContext(&ctx, 1, 0, 0), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyCreateHandle(&handle), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyRegisterContext(ctx, handle, 0), static_cast<int32_t>(0x80551626u));  // sceNpTrophyRegisterContext
    tr::TrophyFlagArray flags{};
    uint32_t count = 0;
    CHECK_EQ(tr::sceNpTrophyGetTrophyUnlockState(ctx, handle, &flags, &count), tr::kErrorConfNotInstalled);  // sceNpTrophyGetTrophyUnlockState
    int32_t platinum = 0;
    CHECK_EQ(tr::sceNpTrophyUnlockTrophy(ctx, handle, 3, &platinum), tr::kErrorConfNotInstalled);  // sceNpTrophyUnlockTrophy
    CHECK_THROWS_WITH(tr::sceNpTrophyRegisterContext(ctx + 100, handle, 0), "context");
    CHECK_THROWS_WITH(tr::sceNpTrophyGetTrophyUnlockState(ctx, handle + 100, &flags, &count), "handle");
    CHECK_THROWS_WITH(tr::sceNpTrophyUnlockTrophy(ctx, handle, 3, nullptr), "null platinum");
    CHECK_THROWS_WITH(tr::sceNpTrophyRegisterContext(ctx, handle, 1), "options");

    // A title that ships a trophy pack fails loudly: packs are not read yet.
    fs::create_directories(app0 / "sce_sys" / "trophy");
    std::ofstream(app0 / "sce_sys" / "trophy" / "trophy00.trp") << "pack";
    CHECK_THROWS_WITH(tr::sceNpTrophyRegisterContext(ctx, handle, 0), "not modelled");

    CHECK_EQ(tr::sceNpTrophyDestroyHandle(handle), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyDestroyContext(ctx), PS4_OK);
    ps4::libkernel::unmount_all();
    fs::remove_all(app0);
}

int main() { return tf::run_all(); }
