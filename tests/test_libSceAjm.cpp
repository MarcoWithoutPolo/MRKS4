// Tests for libSceAjm (AGENTS.md §4): native API ps4::libSceAjm::*.

#include <stdexcept>

#include "ps4/libSceAjm.h"
#include "test_framework.hpp"

namespace aj = ps4::libSceAjm;

TEST_CASE(contexts_modules_and_instances) {
    uint32_t ctx = 0;
    CHECK_EQ(aj::sceAjmInitialize(0, &ctx), PS4_OK);  // sceAjmInitialize
    CHECK(ctx > 0);
    uint32_t inst = 0;
    CHECK_THROWS_WITH(aj::sceAjmInstanceCreate(ctx, aj::kCodecAt9, 0x11, &inst), "not registered");
    CHECK_EQ(aj::sceAjmModuleRegister(ctx, aj::kCodecAt9, 0), PS4_OK);  // sceAjmModuleRegister
    CHECK_THROWS_WITH(aj::sceAjmModuleRegister(ctx, aj::kCodecAt9, 0), "already registered");
    CHECK_THROWS_WITH(aj::sceAjmModuleRegister(ctx, 7, 0), "does not exist");
    CHECK_EQ(aj::sceAjmInstanceCreate(ctx, aj::kCodecAt9, 0x11, &inst), PS4_OK);  // sceAjmInstanceCreate
    uint32_t other = 0;
    CHECK_EQ(aj::sceAjmInstanceCreate(ctx, aj::kCodecAt9, 0x11, &other), PS4_OK);
    CHECK(other != inst);
    CHECK_EQ(aj::sceAjmInstanceDestroy(ctx, inst), PS4_OK);  // sceAjmInstanceDestroy
    CHECK_THROWS_WITH(aj::sceAjmInstanceDestroy(ctx, inst), "does not exist");
    CHECK_EQ(aj::sceAjmModuleUnregister(ctx, aj::kCodecAt9), PS4_OK);  // sceAjmModuleUnregister
    CHECK_THROWS_WITH(aj::sceAjmModuleUnregister(ctx, aj::kCodecAt9), "not registered");
    CHECK_EQ(aj::sceAjmFinalize(ctx), PS4_OK);  // sceAjmFinalize
    CHECK_THROWS_WITH(aj::sceAjmFinalize(ctx), "does not exist");
    CHECK_THROWS_WITH(aj::sceAjmInitialize(1, &ctx), "reserved");
}

int main() { return tf::run_all(); }
