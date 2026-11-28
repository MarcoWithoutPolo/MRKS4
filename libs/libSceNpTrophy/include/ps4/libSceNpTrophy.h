#pragma once
// libSceNpTrophy — clean-room native replacement (trophy handles, contexts, unlocks).
//
// Handles and contexts live in this process. A context belongs to one user and service
// label; titles use the logged-in user (libSceUserService::kUserId) and service label 0.
// Error codes are SCE_NP_TROPHY_ERROR_* values from the psdevwiki PS4 error table (see
// docs/np_offline.md); invalid handles / contexts / arguments fail loudly.
//
// Local trophy store (owner decision): trophies work offline, as on a console. The title's
// trophy pack (/app0/sce_sys/trophy/trophy00.trp) is encrypted with console keys and is never
// read or decrypted; it only has to exist. Registering a context loads the trophies the user
// unlocked in earlier runs from ps4fs/trophy/ (next to the title's writable folders, outside
// every mount the title can see); unlocking one saves it there at once. Without the pack's
// definitions:
//   * the title's trophy count is unknown: unlock-state queries report the trophies known to
//     exist, ids 0 .. the highest unlocked one;
//   * which trophy is the platinum and when it unlocks is unknown: no platinum is ever
//     unlocked, and the unlock call leaves the platinum-id output as the title set it;
//   * trophy names, descriptions and icons stay unavailable (those functions are stubs).
// Without a pack, registering fails with kErrorConfNotInstalled, as on a console where the
// pack is not installed.

#include <cstdint>
#include <filesystem>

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

/// SCE_NP_TROPHY_ERROR_TITLE_CONF_NOT_INSTALLED: registering a context without a trophy pack.
inline constexpr int32_t kErrorConfNotInstalled = static_cast<int32_t>(0x80551626u);
inline constexpr int32_t kErrorInvalidTrophyId = static_cast<int32_t>(0x8055160Au);        // INVALID_TROPHY_ID
inline constexpr int32_t kErrorTrophyAlreadyUnlocked = static_cast<int32_t>(0x8055160Cu);  // TROPHY_ALREADY_UNLOCKED
inline constexpr int32_t kErrorNotRegistered = static_cast<int32_t>(0x8055160Fu);          // NOT_REGISTERED
inline constexpr int32_t kErrorAlreadyRegistered = static_cast<int32_t>(0x80551610u);      // ALREADY_REGISTERED
/// Trophy ids a context can hold: the bits of a TrophyFlagArray.
inline constexpr int32_t kMaxTrophies = 128;
/// Guest path of the trophy pack.
inline constexpr const char* kTrophyPackPath = "/app0/sce_sys/trophy/trophy00.trp";

/// SceNpTrophyFlagArray: one bit per trophy id (bit i of word i / 32).
struct TrophyFlagArray {
    uint32_t bits[4];
};

/// Registers the context with the local trophy store (see above): PS4_OK and the user's
/// earlier unlocks are loaded; kErrorConfNotInstalled without a trophy pack;
/// kErrorAlreadyRegistered the second time. Throws for unknown contexts / handles and options.
PS4_API int32_t sceNpTrophyRegisterContext(int32_t context, int32_t handle, uint64_t options);
/// Unlock flags of a registered context (bit = unlocked) and the trophies known to exist
/// (the highest unlocked id + 1; 0 before the first unlock). kErrorNotRegistered otherwise.
/// Throws for unknown contexts / handles and NULL outputs.
PS4_API int32_t sceNpTrophyGetTrophyUnlockState(int32_t context, int32_t handle, TrophyFlagArray* flags,
                                                uint32_t* count);
/// Unlocks `trophy_id` and saves it: kErrorNotRegistered, kErrorInvalidTrophyId (outside
/// 0 .. kMaxTrophies - 1), kErrorTrophyAlreadyUnlocked. `*platinum_id` is not written (no
/// platinum is known, see above). Throws for unknown contexts / handles and a NULL output.
PS4_API int32_t sceNpTrophyUnlockTrophy(int32_t context, int32_t handle, int32_t trophy_id, int32_t* platinum_id);
/// The store file of a user and service label (tests, diagnostics); needs the /data mount.
PS4_API std::filesystem::path trophy_store_file(int32_t user_id, uint32_t service_label);

}  // namespace ps4::libSceNpTrophy

PS4_DECLARE_NID_TABLE(libSceNpTrophy);
