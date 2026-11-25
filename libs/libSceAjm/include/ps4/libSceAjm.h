#pragma once
// libSceAjm — clean-room native replacement (the audio decoding engine: contexts, codec
// modules, decoder instances, batches of jobs).
//
// Decoding is pluggable (docs/audio.md). For now every codec decodes to silence, with a
// warning in the log, so titles keep running until a real decoder is added. Error codes of
// this library are not in our references: misuse fails loudly instead of returning a guessed
// code.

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

}  // namespace ps4::libSceAjm

PS4_DECLARE_NID_TABLE(libSceAjm);
