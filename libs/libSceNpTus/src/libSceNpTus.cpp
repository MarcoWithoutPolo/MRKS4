// libSceNpTus: hand-written functions. Generated stubs live in libSceNpTus_stubs.gen.cpp.

#include "ps4/libSceNpTus.h"

#include <mutex>

#include "ps4/libSceUserService.h"

namespace {
std::mutex g_lock;
ps4::libSceNpTus::ThreadParam g_thread_param{0, 0};
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpTus {

int32_t sceNpTusSetThreadParam(int32_t priority, uint64_t cpu_affinity_mask) {
    const std::lock_guard<std::mutex> guard(g_lock);
    g_thread_param = {priority, cpu_affinity_mask};
    return PS4_OK;
}

ThreadParam thread_param() {
    const std::lock_guard<std::mutex> guard(g_lock);
    return g_thread_param;
}

int32_t sceNpTssCreateNpTitleCtxA(uint32_t /*service_label*/, int32_t user_id) {
    if (user_id != libSceUserService::kUserId) return kErrorUserNotFound;
    return kErrorNotSignedUp;  // no PSN account: no storage on PSN for this user
}

}  // namespace ps4::libSceNpTus

// ---- Guest entry points -------------------------------------------------------
namespace tus = ps4::libSceNpTus;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpTusSetThreadParam(int32_t priority, uint64_t cpu_affinity_mask) {
    return ps4::guest_call<&tus::sceNpTusSetThreadParam>("sceNpTusSetThreadParam", priority, cpu_affinity_mask);
}
PS4_REGISTER_NID("6GKDdRCFx8c", "sceNpTusSetThreadParam", sceNpTusSetThreadParam);

PS4_API int32_t PS4_SYSV_ABI sceNpTssCreateNpTitleCtxA(uint32_t service_label, int32_t user_id) {
    return ps4::guest_call<&tus::sceNpTssCreateNpTitleCtxA>("sceNpTssCreateNpTitleCtxA", service_label, user_id);
}
PS4_REGISTER_NID("lBtrk+7lk14", "sceNpTssCreateNpTitleCtxA", sceNpTssCreateNpTitleCtxA);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpTus)
