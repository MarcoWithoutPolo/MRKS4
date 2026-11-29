#pragma once
// libScePlayGo — clean-room native replacement for PlayGo (play while a title installs).
//
// A relinked title runs from a complete dump: every chunk is installed and on fast local
// storage, nothing is left to download and nothing is scheduled. The functions answer
// accordingly. Values and layouts are taken from how titles call them: a chunk counts as
// ready when its locus is kLocusLocalFast (3).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libScePlayGo {

inline constexpr int8_t kLocusLocalFast = 3;
inline constexpr uint32_t kHandle = 1;  // the one PlayGo handle a process gets
// Background install speeds (SCE_PLAYGO_INSTALL_SPEED_*).
inline constexpr int32_t kInstallSpeedSuspended = 0;
inline constexpr int32_t kInstallSpeedTrickle = 1;
inline constexpr int32_t kInstallSpeedFull = 2;

struct InitParams {
    const void* buffer;  ///< work memory the title lends PlayGo (unused here)
    uint32_t size;
    uint32_t reserved;
};
struct Progress {
    uint64_t progress_size;  ///< bytes available
    uint64_t total_size;     ///< bytes in the requested chunks
};
struct ToDo {
    uint16_t chunk_id;
    int8_t locus;
    int8_t reserved;
};

/// Starts PlayGo. Calling it again while initialized is harmless. Throws on a null param.
PS4_API int32_t scePlayGoInitialize(const InitParams* params);
PS4_API int32_t scePlayGoTerminate();
/// Requires scePlayGoInitialize; *handle = kHandle.
PS4_API int32_t scePlayGoOpen(uint32_t* handle, const void* param);
PS4_API int32_t scePlayGoClose(uint32_t handle);
/// Every chunk: kLocusLocalFast.
PS4_API int32_t scePlayGoGetLocus(uint32_t handle, const uint16_t* chunk_ids, uint32_t count, int8_t* loci);
/// The title's chunk ids, 0 .. N-1, N from the chunk_count of its own
/// /app0/sce_sys/playgo-manifest.xml (Bloodborne's: 3). Writes at most `count` ids and sets
/// *entries to how many were written; NULL `chunk_ids`: *entries = N. A title without a
/// readable manifest throws: its chunk list is in playgo-chunk.dat, whose format is not in
/// our references.
PS4_API int32_t scePlayGoGetChunkId(uint32_t handle, uint16_t* chunk_ids, uint32_t count, uint32_t* entries);
/// The chunk count scePlayGoGetChunkId reports (for tests).
PS4_API uint32_t chunk_count();
/// Complete: progress == total == the size of /app0 (never 0, so ratios are safe).
PS4_API int32_t scePlayGoGetProgress(uint32_t handle, const uint16_t* chunk_ids, uint32_t count, Progress* out);
/// Nothing left to install: 0 seconds.
PS4_API int32_t scePlayGoGetEta(uint32_t handle, const uint16_t* chunk_ids, uint32_t count, int64_t* eta);
/// The background install speed: kInstallSpeedFull until the title sets another (nothing
/// installs in the background, so the setting changes nothing else).
PS4_API int32_t scePlayGoGetInstallSpeed(uint32_t handle, int32_t* speed);
/// Records kInstallSpeedSuspended / Trickle / Full (Bloodborne sets one); other values throw.
PS4_API int32_t scePlayGoSetInstallSpeed(uint32_t handle, int32_t speed);
/// Nothing to schedule: the list is accepted and stays empty.
PS4_API int32_t scePlayGoSetToDoList(uint32_t handle, const ToDo* list, uint32_t count);
PS4_API int32_t scePlayGoGetToDoList(uint32_t handle, ToDo* list, uint32_t count, uint32_t* entries);
/// Recorded (language_mask() returns it); every language's chunks are installed anyway.
PS4_API int32_t scePlayGoSetLanguageMask(uint32_t handle, uint64_t mask);
/// The recorded mask; until scePlayGoSetLanguageMask, kAllLanguages (every language's chunks
/// are installed).
inline constexpr uint64_t kAllLanguages = ~uint64_t{0};
PS4_API int32_t scePlayGoGetLanguageMask(uint32_t handle, uint64_t* mask);
PS4_API uint64_t language_mask();

}  // namespace ps4::libScePlayGo

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
PS4_DECLARE_NID_TABLE(libScePlayGo);
