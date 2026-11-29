// Tests for libSceNpTrophy (AGENTS.md §4): native API ps4::libSceNpTrophy::*.

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>

#include "ps4/libSceNpTrophy.h"
#include "ps4/libkernel.h"
#include "test_framework.hpp"

namespace tr = ps4::libSceNpTrophy;

namespace {
// Removes a test folder. On Windows a file in it can stay locked for a moment after it was
// closed (a scanner or the indexer looking at it): retry instead of failing the test.
void remove_tree(const std::filesystem::path& root) {
    for (int attempt = 0;; ++attempt) {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        if (!ec || attempt == 50) {
            if (ec) throw std::filesystem::filesystem_error("cannot remove test folder", root, ec);
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
}  // namespace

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
    const fs::path root = fs::temp_directory_path() / "ps4rl_trophy_nopack";
    remove_tree(root);
    fs::create_directories(root / "app0" / "sce_sys");
    fs::create_directories(root / "ps4fs" / "data");
    ps4::libkernel::mount("/app0", root / "app0", true);
    ps4::libkernel::mount("/data", root / "ps4fs" / "data", false);

    int32_t ctx = 0, handle = 0;
    CHECK_EQ(tr::sceNpTrophyCreateContext(&ctx, 1, 0, 0), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyCreateHandle(&handle), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyRegisterContext(ctx, handle, 0), static_cast<int32_t>(0x80551626u));
    tr::TrophyFlagArray flags{};
    uint32_t count = 0;
    CHECK_EQ(tr::sceNpTrophyGetTrophyUnlockState(ctx, handle, &flags, &count), tr::kErrorNotRegistered);
    int32_t platinum = 0;
    CHECK_EQ(tr::sceNpTrophyUnlockTrophy(ctx, handle, 3, &platinum), tr::kErrorNotRegistered);
    CHECK_THROWS_WITH(tr::sceNpTrophyRegisterContext(ctx + 100, handle, 0), "context");
    CHECK_THROWS_WITH(tr::sceNpTrophyGetTrophyUnlockState(ctx, handle + 100, &flags, &count), "handle");
    CHECK_THROWS_WITH(tr::sceNpTrophyUnlockTrophy(ctx, handle, 3, nullptr), "null platinum");
    CHECK_THROWS_WITH(tr::sceNpTrophyRegisterContext(ctx, handle, 1), "options");
    CHECK_EQ(tr::sceNpTrophyDestroyHandle(handle), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyDestroyContext(ctx), PS4_OK);
    ps4::libkernel::unmount_all();
    remove_tree(root);
}

TEST_CASE(local_trophy_store_keeps_unlocks_across_runs) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "ps4rl_trophy_store";
    remove_tree(root);
    fs::create_directories(root / "app0" / "sce_sys" / "trophy");
    fs::create_directories(root / "ps4fs" / "data");
    std::ofstream(root / "app0" / "sce_sys" / "trophy" / "trophy00.trp") << "encrypted pack (never read)";
    ps4::libkernel::mount("/app0", root / "app0", true);
    ps4::libkernel::mount("/data", root / "ps4fs" / "data", false);
    CHECK(tr::trophy_store_file(1, 0) == root / "ps4fs" / "trophy" / "user1_label0.txt");

    int32_t ctx = 0, handle = 0;
    CHECK_EQ(tr::sceNpTrophyCreateContext(&ctx, 1, 0, 0), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyCreateHandle(&handle), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyRegisterContext(ctx, handle, 0), PS4_OK);  // sceNpTrophyRegisterContext
    CHECK_EQ(tr::sceNpTrophyRegisterContext(ctx, handle, 0), tr::kErrorAlreadyRegistered);
    tr::TrophyFlagArray flags{};
    uint32_t count = 99;
    CHECK_EQ(tr::sceNpTrophyGetTrophyUnlockState(ctx, handle, &flags, &count), PS4_OK);  // sceNpTrophyGetTrophyUnlockState
    CHECK_EQ(count, 0u);  // nothing unlocked, nothing known
    int32_t platinum = -7;
    CHECK_EQ(tr::sceNpTrophyUnlockTrophy(ctx, handle, 3, &platinum), PS4_OK);  // sceNpTrophyUnlockTrophy
    CHECK_EQ(platinum, -7);  // not written: no platinum is known
    CHECK_EQ(tr::sceNpTrophyUnlockTrophy(ctx, handle, 40, &platinum), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyUnlockTrophy(ctx, handle, 3, &platinum), tr::kErrorTrophyAlreadyUnlocked);
    CHECK_EQ(tr::sceNpTrophyUnlockTrophy(ctx, handle, 128, &platinum), tr::kErrorInvalidTrophyId);
    CHECK_EQ(tr::sceNpTrophyUnlockTrophy(ctx, handle, -1, &platinum), tr::kErrorInvalidTrophyId);
    CHECK_EQ(tr::sceNpTrophyGetTrophyUnlockState(ctx, handle, &flags, &count), PS4_OK);
    CHECK_EQ(count, 41u);
    CHECK_EQ(flags.bits[0], 1u << 3);
    CHECK_EQ(flags.bits[1], 1u << 8);  // id 40
    CHECK_EQ(flags.bits[2] | flags.bits[3], 0u);
    CHECK_EQ(tr::sceNpTrophyDestroyContext(ctx), PS4_OK);

    // The next run (a new context) sees the same unlocks.
    CHECK_EQ(tr::sceNpTrophyCreateContext(&ctx, 1, 0, 0), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyRegisterContext(ctx, handle, 0), PS4_OK);
    flags = {};
    CHECK_EQ(tr::sceNpTrophyGetTrophyUnlockState(ctx, handle, &flags, &count), PS4_OK);
    CHECK_EQ(count, 41u);
    CHECK_EQ(flags.bits[0], 1u << 3);
    CHECK_EQ(tr::sceNpTrophyUnlockTrophy(ctx, handle, 40, &platinum), tr::kErrorTrophyAlreadyUnlocked);
    // The pack was not touched.
    {
        std::ifstream pack(root / "app0" / "sce_sys" / "trophy" / "trophy00.trp");
        std::string text;
        std::getline(pack, text);
        CHECK_EQ(text, std::string("encrypted pack (never read)"));
    }
    CHECK_EQ(tr::sceNpTrophyDestroyHandle(handle), PS4_OK);
    CHECK_EQ(tr::sceNpTrophyDestroyContext(ctx), PS4_OK);
    ps4::libkernel::unmount_all();
    remove_tree(root);
}

int main() { return tf::run_all(); }
