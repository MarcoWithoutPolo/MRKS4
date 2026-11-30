// Tests for libSceAjm (AGENTS.md §4): native API ps4::libSceAjm::*.

#include <cstring>
#include <stdexcept>
#include <vector>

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

namespace {
// Mono, 48 kHz, 256-byte frames, one frame per superframe (the ATRAC9 tests' config).
const uint8_t kMonoConfig[4] = {0xFE, 0x70, 0x1F, 0xE0};
}  // namespace

TEST_CASE(batches_initialize_an_at9_instance_and_report_codec_info) {
    uint32_t ctx = 0, inst = 0, stereo = 0;
    CHECK_EQ(aj::sceAjmInitialize(0, &ctx), PS4_OK);
    CHECK_EQ(aj::sceAjmModuleRegister(ctx, aj::kCodecAt9, 0), PS4_OK);
    CHECK_EQ(aj::sceAjmInstanceCreate(ctx, aj::kCodecAt9, 0x409, &inst), PS4_OK);  // mono, as FMOD asks
    CHECK_EQ(aj::sceAjmInstanceCreate(ctx, aj::kCodecAt9, 0x411, &stereo), PS4_OK);

    // Bloodborne's seek batch: initialize (config word), codec info, start.
    alignas(16) uint8_t buffer[0x120] = {};
    uint8_t config_in[8] = {};
    std::memcpy(config_in, kMonoConfig, 4);
    aj::SidebandResult init_result{0xEE, 0xEE};
    uint8_t* job = buffer;
    job = static_cast<uint8_t*>(aj::sceAjmBatchJobControlBufferRa(job, inst, 0x6001, config_in, 8, &init_result,
                                                                    sizeof init_result, nullptr));  // sceAjmBatchJobControlBufferRa
    CHECK(job == buffer + aj::kControlJobBytes);
    uint8_t info[0x18];
    std::memset(info, 0xEE, sizeof info);
    job = static_cast<uint8_t*>(aj::sceAjmBatchJobRunBufferRa(job, inst, 0x801, nullptr, 0, nullptr, 0, info,
                                                                sizeof info, nullptr));  // sceAjmBatchJobRunBufferRa
    CHECK(job == buffer + aj::kControlJobBytes + aj::kRunJobBytes);
    aj::BatchError err;
    std::memset(&err, 0xEE, sizeof err);
    uint32_t batch = 0;
    CHECK_EQ(aj::sceAjmBatchStartBuffer(ctx, buffer, static_cast<uint64_t>(job - buffer), 90, &err, &batch),
             PS4_OK);  // sceAjmBatchStartBuffer
    CHECK(batch > 0);
    CHECK_EQ(err.code, 0);
    CHECK_EQ(init_result.result, 0u);
    aj::SidebandResult r{};
    std::memcpy(&r, info, sizeof r);
    CHECK_EQ(r.result, 0u);
    aj::SidebandAt9Info at9{};
    std::memcpy(&at9, info + 8, sizeof at9);
    CHECK_EQ(at9.superframe_size, 256u);  // what the title compares with its block align
    CHECK_EQ(at9.frames_per_superframe, 1u);
    CHECK_EQ(at9.frame_samples, 256u);

    // The batch already ran: Cancel has nothing to do, Wait returns 0 (NULL error is allowed).
    CHECK_EQ(aj::pending_batches(ctx), std::size_t{1});
    CHECK_EQ(aj::sceAjmBatchCancel(ctx, batch), PS4_OK);  // sceAjmBatchCancel
    CHECK_EQ(aj::sceAjmBatchWait(ctx, batch, 0xFFFFFFFFu, nullptr), PS4_OK);  // sceAjmBatchWait
    CHECK_EQ(aj::pending_batches(ctx), std::size_t{0});
    CHECK_THROWS_WITH(aj::sceAjmBatchWait(ctx, batch, 0, &err), "was not started");

    // A mono stream on FMOD's pooled 2-channel instance is fine (the count is a maximum); a
    // stereo stream on a mono instance is not.
    aj::sceAjmBatchJobControlBufferRa(buffer, stereo, 0x6001, config_in, 8, &init_result, sizeof init_result, nullptr);
    CHECK_EQ(aj::sceAjmBatchStartBuffer(ctx, buffer, aj::kControlJobBytes, 90, &err, &batch), PS4_OK);
    CHECK_EQ(aj::sceAjmBatchWait(ctx, batch, 0, nullptr), PS4_OK);
    const uint8_t stereo_config[8] = {0xFE, 0x74, 0x1F, 0xF0, 0, 0, 0, 0};  // the spec's stereo example
    aj::sceAjmBatchJobControlBufferRa(buffer, inst, 0x6001, stereo_config, 8, &init_result, sizeof init_result, nullptr);
    CHECK_THROWS_WITH(aj::sceAjmBatchStartBuffer(ctx, buffer, aj::kControlJobBytes, 90, &err, &batch),
                      "more than the instance's 1");
    // Misuse fails loudly.
    aj::sceAjmBatchJobControlBufferRa(buffer, inst, 0x10001, config_in, 8, &init_result, sizeof init_result, nullptr);
    CHECK_THROWS_WITH(aj::sceAjmBatchStartBuffer(ctx, buffer, aj::kControlJobBytes, 90, &err, &batch), "0x10001");
    uint32_t fresh = 0;
    CHECK_EQ(aj::sceAjmInstanceCreate(ctx, aj::kCodecAt9, 0x411, &fresh), PS4_OK);
    aj::sceAjmBatchJobRunBufferRa(buffer, fresh, 0x801, nullptr, 0, nullptr, 0, info, sizeof info, nullptr);
    CHECK_THROWS_WITH(aj::sceAjmBatchStartBuffer(ctx, buffer, aj::kRunJobBytes, 90, &err, &batch), "before initialize");
    aj::sceAjmBatchJobRunBufferRa(buffer, inst, 0x801, nullptr, 0, nullptr, 0, info, 8, nullptr);
    CHECK_THROWS_WITH(aj::sceAjmBatchStartBuffer(ctx, buffer, aj::kRunJobBytes, 90, &err, &batch), "24 needed");
    std::memset(buffer, 0, sizeof buffer);
    CHECK_THROWS_WITH(aj::sceAjmBatchStartBuffer(ctx, buffer, aj::kRunJobBytes, 90, &err, &batch), "not a job");
    CHECK_EQ(aj::sceAjmBatchStartBuffer(ctx, buffer, 0, 10, &err, &batch), PS4_OK);  // an empty batch
    CHECK_EQ(aj::sceAjmBatchWait(ctx, batch, 0, &err), PS4_OK);

    aj::BatchInfo binfo{buffer, 0x50, 0x120, buffer, nullptr};
    aj::BatchError e{static_cast<int32_t>(0x80930012u), 0, buffer, 0, 0, nullptr};
    CHECK_EQ(aj::sceAjmBatchErrorDump(&binfo, &e), PS4_OK);  // sceAjmBatchErrorDump
    CHECK_EQ(aj::sceAjmFinalize(ctx), PS4_OK);
}

int main() { return tf::run_all(); }
