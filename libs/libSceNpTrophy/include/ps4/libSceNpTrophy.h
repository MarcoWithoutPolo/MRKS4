#pragma once
// libSceNpTrophy — clean-room native replacement (trophy handles, contexts, unlocks).
//
// Handles and contexts live in this process. A context belongs to one user and service
// label; titles use the logged-in user (libSceUserService::kUserId) and service label 0.
// Error codes of this library are not in our references except where noted, so invalid
// arguments fail loudly instead of returning a guessed code.
//
// Trophy definitions come from the title's trophy pack (/app0/sce_sys/trophy/trophy00.trp).
// Retail packs are encrypted, so they are not read: without a pack, registering a context
// fails with kErrorConfNotInstalled, as on a console where the pack is not installed; with a
// pack present it fails loudly (not modelled). A context that is not registered answers
// unlock-state queries and unlocks with the same code. That reuse is our choice, not a
// confirmed value: titles only test the result for < 0.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpTrophy {

/// Creates a request handle (1, 2, ...). Throws for a NULL out pointer.
PS4_API int32_t sceNpTrophyCreateHandle(int32_t* handle);
/// Destroys a handle. Throws for a handle that does not exist.
PS4_API int32_t sceNpTrophyDestroyHandle(int32_t handle);
/// Creates the trophy context of `user_id` / `service_label` (1, 2, ...). Throws for a NULL
/// out pointer, a user that is not logged in, options (not modelled) or a second context
/// for the same user and label.
PS4_API int32_t sceNpTrophyCreateContext(int32_t* context, int32_t user_id, uint32_t service_label,
                                         uint64_t options);
/// Destroys a context. Throws for a context that does not exist.
PS4_API int32_t sceNpTrophyDestroyContext(int32_t context);

/// Registering a context whose trophy pack is not installed.
inline constexpr int32_t kErrorConfNotInstalled = static_cast<int32_t>(0x80551626u);
/// Guest path of the trophy pack.
inline constexpr const char* kTrophyPackPath = "/app0/sce_sys/trophy/trophy00.trp";

/// SceNpTrophyFlagArray: one bit per trophy id (bit i of word i / 32).
struct TrophyFlagArray {
    uint32_t bits[4];
};

/// kErrorConfNotInstalled when the title has no trophy pack; a pack throws (not modelled).
/// Throws for unknown contexts / handles and for options.
PS4_API int32_t sceNpTrophyRegisterContext(int32_t context, int32_t handle, uint64_t options);
/// Unlock flags and trophy count of a registered context. No context is ever registered (see
/// above), so this returns kErrorConfNotInstalled. Throws for unknown contexts / handles and
/// NULL outputs.
PS4_API int32_t sceNpTrophyGetTrophyUnlockState(int32_t context, int32_t handle, TrophyFlagArray* flags,
                                                uint32_t* count);
/// Unlocks `trophy_id` in a registered context: kErrorConfNotInstalled as above. Throws for
/// unknown contexts / handles and a NULL platinum id output.
PS4_API int32_t sceNpTrophyUnlockTrophy(int32_t context, int32_t handle, int32_t trophy_id, int32_t* platinum_id);

}  // namespace ps4::libSceNpTrophy

PS4_DECLARE_NID_TABLE(libSceNpTrophy);
