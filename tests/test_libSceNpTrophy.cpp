// Tests for libSceNpTrophy (AGENTS.md §4): native API ps4::libSceNpTrophy::*.

#include <stdexcept>

#include "ps4/libSceNpTrophy.h"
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

int main() { return tf::run_all(); }
