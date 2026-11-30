#pragma once
// libSceAjm — clean-room native replacement (the audio decoding engine: contexts, codec
// modules, decoder instances, batches of jobs).
//
// ATRAC9 decodes through the clean-room decoder (ps4/atrac9.h) when a batch runs; other codecs
// are not decoded yet and fail loudly. Error codes of this library are not in our references:
// misuse fails loudly instead of returning a guessed code.

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceAjm {

/// SceAjmCodecType values. The test title registers kCodecAt9 (ATRAC9).
inline constexpr uint32_t kCodecMp3 = 0, kCodecAt9 = 1, kCodecAac = 2;
inline constexpr uint32_t kCodecCount = 3;

/// Creates a context (ids 1, 2, ...). `reserved` must be 0; NULL output throws.
PS4_API int32_t sceAjmInitialize(int64_t reserved, uint32_t* context);
/// Destroys a context and everything in it. Throws for an unknown context.
PS4_API int32_t sceAjmFinalize(uint32_t context);
/// Makes `codec` available in `context`. Throws for unknown contexts / codecs, a codec
/// registered twice and reserved != 0.
PS4_API int32_t sceAjmModuleRegister(uint32_t context, uint32_t codec, int64_t reserved);
/// Removes a codec. Throws when it is not registered.
PS4_API int32_t sceAjmModuleUnregister(uint32_t context, uint32_t codec);
/// Creates a decoder instance of a registered codec; `flags` (output format and channel
/// count, as titles compute them) are kept for the jobs. Writes the instance id (1, 2, ...).
PS4_API int32_t sceAjmInstanceCreate(uint32_t context, uint32_t codec, uint64_t flags, uint32_t* instance);
/// Destroys an instance. Throws for unknown contexts / instances.
PS4_API int32_t sceAjmInstanceDestroy(uint32_t context, uint32_t instance);

// ---- Batches of jobs ----
// No reference documents the batch API. Flags, sizes and side-band layouts are derived from
// how Bloodborne's FMOD AT9 codec uses it (names inferred). The job records written into the
// title's batch buffer are our own encoding, within the room the title reserves (0x40 bytes
// per control job, 0x50 per run job). A batch runs to completion in sceAjmBatchStartBuffer:
// the title keeps the buffer and the input on its stack and returns before waiting, so the
// jobs must be consumed at start; only the side-band outputs and the PCM outlive the call.
inline constexpr uint64_t kJobMarker = 0x1;                       ///< set on every job
inline constexpr uint64_t kRunGetCodecInfo = 0x800;               ///< run: codec info, no data
inline constexpr uint64_t kRunMultipleFrames = 0x1000;            ///< run: decode many frames (+8 side-band bytes)
inline constexpr uint64_t kControlReset = 0x2000;                 ///< control: reset the decoder
inline constexpr uint64_t kControlInitialize = 0x4000;            ///< control: input = the codec config word
inline constexpr uint64_t kSidebandGapless = uint64_t{1} << 45;   ///< control: input = {u32 total, u16 skip}
inline constexpr uint64_t kSidebandStream = uint64_t{1} << 47;    ///< run: +16 side-band bytes (consumed / written / samples)
inline constexpr uint64_t kControlJobBytes = 0x40, kRunJobBytes = 0x50;

/// Side-band result header (8 bytes) at the start of every job's side-band output.
struct SidebandResult {
    uint32_t result;    ///< 0 = success
    uint32_t internal;
};
/// kRunGetCodecInfo (ATRAC9): the title compares superframe_size with its stream's block align.
struct SidebandAt9Info {
    uint32_t superframe_size;
    uint32_t frames_per_superframe;  ///< (inferred order after superframe_size)
    uint32_t frame_size;
    uint32_t frame_samples;
};
/// kSidebandStream.
struct SidebandStream {
    int32_t input_consumed;   ///< bytes of the input decoded
    int32_t output_written;   ///< bytes of PCM written
    uint64_t total_decoded;   ///< with a gapless total: samples still to come (0 = end); else samples written
};
/// kRunMultipleFrames.
struct SidebandFrames {
    uint32_t frames;
    uint32_t reserved;
};
/// What the title passes to sceAjmBatchStartBuffer and BatchWait for errors (0x20 bytes).
struct BatchError {
    int32_t code;
    uint32_t reserved;
    const void* job;
    uint32_t command;
    uint32_t reserved2;
    const void* job_ra;
};
static_assert(sizeof(BatchError) == 0x20);
/// The title's own batch bookkeeping, handed to sceAjmBatchErrorDump (0x28 bytes).
struct BatchInfo {
    void* buffer;
    uint64_t offset;
    uint64_t size;
    void* last_job;
    const void* last_job_ra;
};
static_assert(sizeof(BatchInfo) == 0x28);

/// Writes a control job at `job` and returns the address after it. Flags other than
/// kJobMarker | kControlReset | kControlInitialize | kSidebandGapless throw.
PS4_API void* sceAjmBatchJobControlBufferRa(void* job, uint32_t instance, uint64_t flags, const void* input,
                                            uint64_t input_size, void* sideband, uint64_t sideband_size,
                                            const void* return_address);
/// Writes a run job (decode, or codec info) at `job` and returns the address after it.
PS4_API void* sceAjmBatchJobRunBufferRa(void* job, uint32_t instance, uint64_t flags, const void* input,
                                        uint64_t input_size, void* output, uint64_t output_size, void* sideband,
                                        uint64_t sideband_size, const void* return_address);
/// Runs the jobs in buffer[0, size) now and writes a batch id (1, 2, ...). `priority` is
/// recorded only. Decoding: ATRAC9 to interleaved signed 16-bit PCM (instance output format 1)
/// with the stream's own channel count; the instance's count (flag bits 3-6) is a maximum,
/// since FMOD reuses a pooled 2-channel instance for mono streams. The error record, if given,
/// is zeroed.
PS4_API int32_t sceAjmBatchStartBuffer(uint32_t context, const void* buffer, uint64_t size, int32_t priority,
                                       BatchError* error, uint32_t* batch);
/// The batch has completed (it ran at start): 0, and it is forgotten. `error` may be NULL.
PS4_API int32_t sceAjmBatchWait(uint32_t context, uint32_t batch, uint32_t timeout, BatchError* error);
/// Nothing left to cancel (the batch completed at start): 0; the title still waits for it.
PS4_API int32_t sceAjmBatchCancel(uint32_t context, uint32_t batch);
/// Logs a batch error the title hands over (its own bookkeeping and error record).
PS4_API int32_t sceAjmBatchErrorDump(const BatchInfo* info, const BatchError* error);
/// Batches started and not waited for yet (tests).
PS4_API std::size_t pending_batches(uint32_t context);

}  // namespace ps4::libSceAjm

PS4_DECLARE_NID_TABLE(libSceAjm);
