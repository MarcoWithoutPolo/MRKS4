#pragma once
// libSceNpTus — clean-room native replacement for NP title user storage (TUS: per-user
// variables and data kept on PSN servers) and title small storage (TSS).
//
// The local user has no PSN account (owner decision, docs/np_offline.md), so creating a
// title context for that user fails with SCE_NP_ERROR_NOT_SIGNED_UP: the result God of War
// checks for to skip its online storage. No request ever reaches a server.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpTus {

inline constexpr int32_t kErrorUserNotFound = static_cast<int32_t>(0x80550007u);  // SCE_NP_ERROR_USER_NOT_FOUND
inline constexpr int32_t kErrorNotSignedUp = static_cast<int32_t>(0x8055000Au);   // SCE_NP_ERROR_NOT_SIGNED_UP

/// Priority and CPU affinity of the library's worker thread. Recorded (thread_param()); no
/// worker runs, since nothing is sent anywhere.
PS4_API int32_t sceNpTusSetThreadParam(int32_t priority, uint64_t cpu_affinity_mask);
struct ThreadParam {
    int32_t priority;
    uint64_t cpu_affinity_mask;
};
PS4_API ThreadParam thread_param();

/// Title context for `user_id`'s storage under a service label: kErrorNotSignedUp for the
/// logged-in user (no PSN account), kErrorUserNotFound for any other id.
PS4_API int32_t sceNpTssCreateNpTitleCtxA(uint32_t service_label, int32_t user_id);

}  // namespace ps4::libSceNpTus

PS4_DECLARE_NID_TABLE(libSceNpTus);
