// libSceNpTus: hand-written functions. Generated stubs live in libSceNpTus_stubs.gen.cpp.

#include "ps4/libSceNpTus.h"

#include <mutex>

#include "ps4/libSceUserService.h"

namespace {
std::mutex g_lock;
ps4::libSceNpTus::ThreadParam g_thread_param{0, 0};

// No title context or request id is ever handed out (none can be created without a PSN account).
int32_t no_such_id(int32_t /*id*/) { return ps4::libSceNpTus::kErrorInvalidId; }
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

int32_t sceNpTusCreateNpTitleCtxA(uint32_t /*service_label*/, int32_t user_id) {
    if (user_id != libSceUserService::kUserId) return kErrorUserNotFound;
    return kErrorNotSignedUp;
}

int32_t sceNpTssCreateNpTitleCtx(uint32_t /*service_label*/, const void* self_np_id) {
    if (self_np_id == nullptr) return kErrorInvalidArgument;
    return kErrorNotSignedUp;
}

int32_t sceNpTusCreateNpTitleCtx(uint32_t /*service_label*/, const void* self_np_id) {
    if (self_np_id == nullptr) return kErrorInvalidArgument;
    return kErrorNotSignedUp;
}

int32_t sceNpTusCreateTitleCtx() { return kErrorNotSignedUp; }

int32_t sceNpTssGetData(int32_t id) { return no_such_id(id); }
int32_t sceNpTssGetDataAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTssGetSmallStorage(int32_t id) { return no_such_id(id); }
int32_t sceNpTssGetSmallStorageAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTssGetStorage(int32_t id) { return no_such_id(id); }
int32_t sceNpTssGetStorageAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAbortRequest(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAddAndGetVariable(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAddAndGetVariableA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAddAndGetVariableAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAddAndGetVariableAVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAddAndGetVariableForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAddAndGetVariableForCrossSaveVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAddAndGetVariableVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusAddAndGetVariableVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusCreateRequest(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotData(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotDataA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotDataAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotDataVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotDataVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotVariable(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotVariableAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotVariableVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteMultiSlotVariableVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteNpTitleCtx(int32_t id) { return no_such_id(id); }
int32_t sceNpTusDeleteRequest(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetData(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetDataA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetDataAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetDataAVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetDataForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetDataForCrossSaveVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetDataVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetDataVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetFriendsDataStatusA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetFriendsDataStatusForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetFriendsVariableA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetFriendsVariableForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotDataStatus(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotDataStatusAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotDataStatusVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotDataStatusVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotVariable(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotVariableA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotVariableAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotVariableAVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotVariableForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotVariableForCrossSaveVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotVariableVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiSlotVariableVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserDataStatus(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserDataStatusA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserDataStatusAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserDataStatusAVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserDataStatusForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserDataStatusForCrossSaveVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserDataStatusVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserDataStatusVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserVariable(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserVariableA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserVariableAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserVariableAVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserVariableForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserVariableForCrossSaveVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserVariableVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusGetMultiUserVariableVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusPollAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetData(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetDataA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetDataAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetDataAVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetDataVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetDataVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetMultiSlotVariable(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetMultiSlotVariableA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetMultiSlotVariableAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetMultiSlotVariableVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetMultiSlotVariableVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusSetTimeout(int32_t id) { return no_such_id(id); }
int32_t sceNpTusTryAndSetVariable(int32_t id) { return no_such_id(id); }
int32_t sceNpTusTryAndSetVariableA(int32_t id) { return no_such_id(id); }
int32_t sceNpTusTryAndSetVariableAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusTryAndSetVariableAVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusTryAndSetVariableForCrossSave(int32_t id) { return no_such_id(id); }
int32_t sceNpTusTryAndSetVariableForCrossSaveVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusTryAndSetVariableVUser(int32_t id) { return no_such_id(id); }
int32_t sceNpTusTryAndSetVariableVUserAsync(int32_t id) { return no_such_id(id); }
int32_t sceNpTusWaitAsync(int32_t id) { return no_such_id(id); }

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

PS4_API int32_t PS4_SYSV_ABI sceNpTusCreateNpTitleCtxA(uint32_t service_label, int32_t user_id) {
    return ps4::guest_call<&tus::sceNpTusCreateNpTitleCtxA>("sceNpTusCreateNpTitleCtxA", service_label, user_id);
}
PS4_REGISTER_NID("1n-dGukBgnY", "sceNpTusCreateNpTitleCtxA", sceNpTusCreateNpTitleCtxA);

PS4_API int32_t PS4_SYSV_ABI sceNpTssCreateNpTitleCtx(uint32_t service_label, const void* self_np_id) {
    return ps4::guest_call<&tus::sceNpTssCreateNpTitleCtx>("sceNpTssCreateNpTitleCtx", service_label, self_np_id);
}
PS4_REGISTER_NID("sRVb2Cf0GHg", "sceNpTssCreateNpTitleCtx", sceNpTssCreateNpTitleCtx);

PS4_API int32_t PS4_SYSV_ABI sceNpTusCreateNpTitleCtx(uint32_t service_label, const void* self_np_id) {
    return ps4::guest_call<&tus::sceNpTusCreateNpTitleCtx>("sceNpTusCreateNpTitleCtx", service_label, self_np_id);
}
PS4_REGISTER_NID("BIkMmUfNKWM", "sceNpTusCreateNpTitleCtx", sceNpTusCreateNpTitleCtx);

PS4_API int32_t PS4_SYSV_ABI sceNpTusCreateTitleCtx() {
    return ps4::guest_call<&tus::sceNpTusCreateTitleCtx>("sceNpTusCreateTitleCtx");
}
PS4_REGISTER_NID("hhy8+oecGac", "sceNpTusCreateTitleCtx", sceNpTusCreateTitleCtx);

PS4_API int32_t PS4_SYSV_ABI sceNpTssGetData(int32_t id) { return ps4::guest_call<&tus::sceNpTssGetData>("sceNpTssGetData", id); }
PS4_REGISTER_NID("-SUR+UoLS6c", "sceNpTssGetData", sceNpTssGetData);
PS4_API int32_t PS4_SYSV_ABI sceNpTssGetDataAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTssGetDataAsync>("sceNpTssGetDataAsync", id); }
PS4_REGISTER_NID("DS2yu3Sjj1o", "sceNpTssGetDataAsync", sceNpTssGetDataAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTssGetSmallStorage(int32_t id) { return ps4::guest_call<&tus::sceNpTssGetSmallStorage>("sceNpTssGetSmallStorage", id); }
PS4_REGISTER_NID("lL+Z3zCKNTs", "sceNpTssGetSmallStorage", sceNpTssGetSmallStorage);
PS4_API int32_t PS4_SYSV_ABI sceNpTssGetSmallStorageAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTssGetSmallStorageAsync>("sceNpTssGetSmallStorageAsync", id); }
PS4_REGISTER_NID("f2Pe4LGS2II", "sceNpTssGetSmallStorageAsync", sceNpTssGetSmallStorageAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTssGetStorage(int32_t id) { return ps4::guest_call<&tus::sceNpTssGetStorage>("sceNpTssGetStorage", id); }
PS4_REGISTER_NID("IVSbAEOxJ6I", "sceNpTssGetStorage", sceNpTssGetStorage);
PS4_API int32_t PS4_SYSV_ABI sceNpTssGetStorageAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTssGetStorageAsync>("sceNpTssGetStorageAsync", id); }
PS4_REGISTER_NID("k5NZIzggbuk", "sceNpTssGetStorageAsync", sceNpTssGetStorageAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAbortRequest(int32_t id) { return ps4::guest_call<&tus::sceNpTusAbortRequest>("sceNpTusAbortRequest", id); }
PS4_REGISTER_NID("2eq1bMwgZYo", "sceNpTusAbortRequest", sceNpTusAbortRequest);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAddAndGetVariable(int32_t id) { return ps4::guest_call<&tus::sceNpTusAddAndGetVariable>("sceNpTusAddAndGetVariable", id); }
PS4_REGISTER_NID("cRVmNrJDbG8", "sceNpTusAddAndGetVariable", sceNpTusAddAndGetVariable);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAddAndGetVariableA(int32_t id) { return ps4::guest_call<&tus::sceNpTusAddAndGetVariableA>("sceNpTusAddAndGetVariableA", id); }
PS4_REGISTER_NID("wPFah4-5Xec", "sceNpTusAddAndGetVariableA", sceNpTusAddAndGetVariableA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAddAndGetVariableAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusAddAndGetVariableAsync>("sceNpTusAddAndGetVariableAsync", id); }
PS4_REGISTER_NID("Q2UmHdK04c8", "sceNpTusAddAndGetVariableAsync", sceNpTusAddAndGetVariableAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAddAndGetVariableAVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusAddAndGetVariableAVUser>("sceNpTusAddAndGetVariableAVUser", id); }
PS4_REGISTER_NID("Nt1runsPVJc", "sceNpTusAddAndGetVariableAVUser", sceNpTusAddAndGetVariableAVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAddAndGetVariableForCrossSave(int32_t id) { return ps4::guest_call<&tus::sceNpTusAddAndGetVariableForCrossSave>("sceNpTusAddAndGetVariableForCrossSave", id); }
PS4_REGISTER_NID("EPeq43CQKxY", "sceNpTusAddAndGetVariableForCrossSave", sceNpTusAddAndGetVariableForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAddAndGetVariableForCrossSaveVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusAddAndGetVariableForCrossSaveVUser>("sceNpTusAddAndGetVariableForCrossSaveVUser", id); }
PS4_REGISTER_NID("4VLlu7EIjzk", "sceNpTusAddAndGetVariableForCrossSaveVUser", sceNpTusAddAndGetVariableForCrossSaveVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAddAndGetVariableVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusAddAndGetVariableVUser>("sceNpTusAddAndGetVariableVUser", id); }
PS4_REGISTER_NID("ukr6FBSrkJw", "sceNpTusAddAndGetVariableVUser", sceNpTusAddAndGetVariableVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusAddAndGetVariableVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusAddAndGetVariableVUserAsync>("sceNpTusAddAndGetVariableVUserAsync", id); }
PS4_REGISTER_NID("lliK9T6ylJg", "sceNpTusAddAndGetVariableVUserAsync", sceNpTusAddAndGetVariableVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusCreateRequest(int32_t id) { return ps4::guest_call<&tus::sceNpTusCreateRequest>("sceNpTusCreateRequest", id); }
PS4_REGISTER_NID("3bh2aBvvmvM", "sceNpTusCreateRequest", sceNpTusCreateRequest);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotData(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotData>("sceNpTusDeleteMultiSlotData", id); }
PS4_REGISTER_NID("0DT5bP6YzBo", "sceNpTusDeleteMultiSlotData", sceNpTusDeleteMultiSlotData);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotDataA(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotDataA>("sceNpTusDeleteMultiSlotDataA", id); }
PS4_REGISTER_NID("iXzUOM9sXU0", "sceNpTusDeleteMultiSlotDataA", sceNpTusDeleteMultiSlotDataA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotDataAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotDataAsync>("sceNpTusDeleteMultiSlotDataAsync", id); }
PS4_REGISTER_NID("OCozl1ZtxRY", "sceNpTusDeleteMultiSlotDataAsync", sceNpTusDeleteMultiSlotDataAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotDataVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotDataVUser>("sceNpTusDeleteMultiSlotDataVUser", id); }
PS4_REGISTER_NID("xutwCvsydkk", "sceNpTusDeleteMultiSlotDataVUser", sceNpTusDeleteMultiSlotDataVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotDataVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotDataVUserAsync>("sceNpTusDeleteMultiSlotDataVUserAsync", id); }
PS4_REGISTER_NID("zDeH4tr+0cQ", "sceNpTusDeleteMultiSlotDataVUserAsync", sceNpTusDeleteMultiSlotDataVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotVariable(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotVariable>("sceNpTusDeleteMultiSlotVariable", id); }
PS4_REGISTER_NID("mYhbiRtkE1Y", "sceNpTusDeleteMultiSlotVariable", sceNpTusDeleteMultiSlotVariable);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotVariableAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotVariableAsync>("sceNpTusDeleteMultiSlotVariableAsync", id); }
PS4_REGISTER_NID("0nDVqcYECoM", "sceNpTusDeleteMultiSlotVariableAsync", sceNpTusDeleteMultiSlotVariableAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotVariableVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotVariableVUser>("sceNpTusDeleteMultiSlotVariableVUser", id); }
PS4_REGISTER_NID("o02Mtf8G6V0", "sceNpTusDeleteMultiSlotVariableVUser", sceNpTusDeleteMultiSlotVariableVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteMultiSlotVariableVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteMultiSlotVariableVUserAsync>("sceNpTusDeleteMultiSlotVariableVUserAsync", id); }
PS4_REGISTER_NID("WCzd3cxhubo", "sceNpTusDeleteMultiSlotVariableVUserAsync", sceNpTusDeleteMultiSlotVariableVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteNpTitleCtx(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteNpTitleCtx>("sceNpTusDeleteNpTitleCtx", id); }
PS4_REGISTER_NID("H3uq7x0sZOI", "sceNpTusDeleteNpTitleCtx", sceNpTusDeleteNpTitleCtx);
PS4_API int32_t PS4_SYSV_ABI sceNpTusDeleteRequest(int32_t id) { return ps4::guest_call<&tus::sceNpTusDeleteRequest>("sceNpTusDeleteRequest", id); }
PS4_REGISTER_NID("CcIH40dYS88", "sceNpTusDeleteRequest", sceNpTusDeleteRequest);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetData(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetData>("sceNpTusGetData", id); }
PS4_REGISTER_NID("XOzszO4ONWU", "sceNpTusGetData", sceNpTusGetData);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetDataA(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetDataA>("sceNpTusGetDataA", id); }
PS4_REGISTER_NID("yWEHUFkY1qI", "sceNpTusGetDataA", sceNpTusGetDataA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetDataAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetDataAsync>("sceNpTusGetDataAsync", id); }
PS4_REGISTER_NID("uHtKS5V1T5k", "sceNpTusGetDataAsync", sceNpTusGetDataAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetDataAVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetDataAVUser>("sceNpTusGetDataAVUser", id); }
PS4_REGISTER_NID("iaH+Sxlw32k", "sceNpTusGetDataAVUser", sceNpTusGetDataAVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetDataForCrossSave(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetDataForCrossSave>("sceNpTusGetDataForCrossSave", id); }
PS4_REGISTER_NID("1TE3OvH61qo", "sceNpTusGetDataForCrossSave", sceNpTusGetDataForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetDataForCrossSaveVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetDataForCrossSaveVUser>("sceNpTusGetDataForCrossSaveVUser", id); }
PS4_REGISTER_NID("-LxFGYCJwww", "sceNpTusGetDataForCrossSaveVUser", sceNpTusGetDataForCrossSaveVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetDataVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetDataVUser>("sceNpTusGetDataVUser", id); }
PS4_REGISTER_NID("GQHCksS7aLs", "sceNpTusGetDataVUser", sceNpTusGetDataVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetDataVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetDataVUserAsync>("sceNpTusGetDataVUserAsync", id); }
PS4_REGISTER_NID("5R6kI-8f+Hk", "sceNpTusGetDataVUserAsync", sceNpTusGetDataVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetFriendsDataStatusA(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetFriendsDataStatusA>("sceNpTusGetFriendsDataStatusA", id); }
PS4_REGISTER_NID("yixh7HDKWfk", "sceNpTusGetFriendsDataStatusA", sceNpTusGetFriendsDataStatusA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetFriendsDataStatusForCrossSave(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetFriendsDataStatusForCrossSave>("sceNpTusGetFriendsDataStatusForCrossSave", id); }
PS4_REGISTER_NID("TDoqRD+CE+M", "sceNpTusGetFriendsDataStatusForCrossSave", sceNpTusGetFriendsDataStatusForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetFriendsVariableA(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetFriendsVariableA>("sceNpTusGetFriendsVariableA", id); }
PS4_REGISTER_NID("C8TY-UnQoXg", "sceNpTusGetFriendsVariableA", sceNpTusGetFriendsVariableA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetFriendsVariableForCrossSave(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetFriendsVariableForCrossSave>("sceNpTusGetFriendsVariableForCrossSave", id); }
PS4_REGISTER_NID("mD6s8HtMdpk", "sceNpTusGetFriendsVariableForCrossSave", sceNpTusGetFriendsVariableForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotDataStatus(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotDataStatus>("sceNpTusGetMultiSlotDataStatus", id); }
PS4_REGISTER_NID("pgcNwFHoOL4", "sceNpTusGetMultiSlotDataStatus", sceNpTusGetMultiSlotDataStatus);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotDataStatusAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotDataStatusAsync>("sceNpTusGetMultiSlotDataStatusAsync", id); }
PS4_REGISTER_NID("Qyek420uZmM", "sceNpTusGetMultiSlotDataStatusAsync", sceNpTusGetMultiSlotDataStatusAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotDataStatusVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotDataStatusVUser>("sceNpTusGetMultiSlotDataStatusVUser", id); }
PS4_REGISTER_NID("NGCeFUl5ckM", "sceNpTusGetMultiSlotDataStatusVUser", sceNpTusGetMultiSlotDataStatusVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotDataStatusVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotDataStatusVUserAsync>("sceNpTusGetMultiSlotDataStatusVUserAsync", id); }
PS4_REGISTER_NID("bHWFSg6jvXc", "sceNpTusGetMultiSlotDataStatusVUserAsync", sceNpTusGetMultiSlotDataStatusVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotVariable(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotVariable>("sceNpTusGetMultiSlotVariable", id); }
PS4_REGISTER_NID("F+eQlfcka98", "sceNpTusGetMultiSlotVariable", sceNpTusGetMultiSlotVariable);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotVariableA(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotVariableA>("sceNpTusGetMultiSlotVariableA", id); }
PS4_REGISTER_NID("GDXlRTxgd+M", "sceNpTusGetMultiSlotVariableA", sceNpTusGetMultiSlotVariableA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotVariableAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotVariableAsync>("sceNpTusGetMultiSlotVariableAsync", id); }
PS4_REGISTER_NID("bcPB2rnhQqo", "sceNpTusGetMultiSlotVariableAsync", sceNpTusGetMultiSlotVariableAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotVariableAVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotVariableAVUser>("sceNpTusGetMultiSlotVariableAVUser", id); }
PS4_REGISTER_NID("AsziNQ9X2uk", "sceNpTusGetMultiSlotVariableAVUser", sceNpTusGetMultiSlotVariableAVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotVariableForCrossSave(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotVariableForCrossSave>("sceNpTusGetMultiSlotVariableForCrossSave", id); }
PS4_REGISTER_NID("m9XZnxw9AmE", "sceNpTusGetMultiSlotVariableForCrossSave", sceNpTusGetMultiSlotVariableForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotVariableForCrossSaveVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotVariableForCrossSaveVUser>("sceNpTusGetMultiSlotVariableForCrossSaveVUser", id); }
PS4_REGISTER_NID("wTuuw4-6HI8", "sceNpTusGetMultiSlotVariableForCrossSaveVUser", sceNpTusGetMultiSlotVariableForCrossSaveVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotVariableVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotVariableVUser>("sceNpTusGetMultiSlotVariableVUser", id); }
PS4_REGISTER_NID("uFxVYJEkcmc", "sceNpTusGetMultiSlotVariableVUser", sceNpTusGetMultiSlotVariableVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiSlotVariableVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiSlotVariableVUserAsync>("sceNpTusGetMultiSlotVariableVUserAsync", id); }
PS4_REGISTER_NID("qp-rTrq1klk", "sceNpTusGetMultiSlotVariableVUserAsync", sceNpTusGetMultiSlotVariableVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserDataStatus(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserDataStatus>("sceNpTusGetMultiUserDataStatus", id); }
PS4_REGISTER_NID("NvHjFkx2rnU", "sceNpTusGetMultiUserDataStatus", sceNpTusGetMultiUserDataStatus);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserDataStatusA(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserDataStatusA>("sceNpTusGetMultiUserDataStatusA", id); }
PS4_REGISTER_NID("lxNDPDnWfMc", "sceNpTusGetMultiUserDataStatusA", sceNpTusGetMultiUserDataStatusA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserDataStatusAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserDataStatusAsync>("sceNpTusGetMultiUserDataStatusAsync", id); }
PS4_REGISTER_NID("0zkr0T+NYvI", "sceNpTusGetMultiUserDataStatusAsync", sceNpTusGetMultiUserDataStatusAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserDataStatusAVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserDataStatusAVUser>("sceNpTusGetMultiUserDataStatusAVUser", id); }
PS4_REGISTER_NID("fJU2TZId210", "sceNpTusGetMultiUserDataStatusAVUser", sceNpTusGetMultiUserDataStatusAVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserDataStatusForCrossSave(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserDataStatusForCrossSave>("sceNpTusGetMultiUserDataStatusForCrossSave", id); }
PS4_REGISTER_NID("cVeBif6zdZ4", "sceNpTusGetMultiUserDataStatusForCrossSave", sceNpTusGetMultiUserDataStatusForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserDataStatusForCrossSaveVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserDataStatusForCrossSaveVUser>("sceNpTusGetMultiUserDataStatusForCrossSaveVUser", id); }
PS4_REGISTER_NID("w-c7U0MW2KY", "sceNpTusGetMultiUserDataStatusForCrossSaveVUser", sceNpTusGetMultiUserDataStatusForCrossSaveVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserDataStatusVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserDataStatusVUser>("sceNpTusGetMultiUserDataStatusVUser", id); }
PS4_REGISTER_NID("xwJIlK0bHgA", "sceNpTusGetMultiUserDataStatusVUser", sceNpTusGetMultiUserDataStatusVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserDataStatusVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserDataStatusVUserAsync>("sceNpTusGetMultiUserDataStatusVUserAsync", id); }
PS4_REGISTER_NID("I5dlIKkHNkQ", "sceNpTusGetMultiUserDataStatusVUserAsync", sceNpTusGetMultiUserDataStatusVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserVariable(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserVariable>("sceNpTusGetMultiUserVariable", id); }
PS4_REGISTER_NID("6G9+4eIb+cY", "sceNpTusGetMultiUserVariable", sceNpTusGetMultiUserVariable);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserVariableA(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserVariableA>("sceNpTusGetMultiUserVariableA", id); }
PS4_REGISTER_NID("Gjixv5hqRVY", "sceNpTusGetMultiUserVariableA", sceNpTusGetMultiUserVariableA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserVariableAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserVariableAsync>("sceNpTusGetMultiUserVariableAsync", id); }
PS4_REGISTER_NID("YRje5yEXS0U", "sceNpTusGetMultiUserVariableAsync", sceNpTusGetMultiUserVariableAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserVariableAVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserVariableAVUser>("sceNpTusGetMultiUserVariableAVUser", id); }
PS4_REGISTER_NID("fVvocpq4mG4", "sceNpTusGetMultiUserVariableAVUser", sceNpTusGetMultiUserVariableAVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserVariableForCrossSave(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserVariableForCrossSave>("sceNpTusGetMultiUserVariableForCrossSave", id); }
PS4_REGISTER_NID("Q5uQeScvTPE", "sceNpTusGetMultiUserVariableForCrossSave", sceNpTusGetMultiUserVariableForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserVariableForCrossSaveVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserVariableForCrossSaveVUser>("sceNpTusGetMultiUserVariableForCrossSaveVUser", id); }
PS4_REGISTER_NID("Djuj2+1VNL0", "sceNpTusGetMultiUserVariableForCrossSaveVUser", sceNpTusGetMultiUserVariableForCrossSaveVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserVariableVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserVariableVUser>("sceNpTusGetMultiUserVariableVUser", id); }
PS4_REGISTER_NID("zB0vaHTzA6g", "sceNpTusGetMultiUserVariableVUser", sceNpTusGetMultiUserVariableVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusGetMultiUserVariableVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusGetMultiUserVariableVUserAsync>("sceNpTusGetMultiUserVariableVUserAsync", id); }
PS4_REGISTER_NID("xZXQuNSTC6o", "sceNpTusGetMultiUserVariableVUserAsync", sceNpTusGetMultiUserVariableVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusPollAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusPollAsync>("sceNpTusPollAsync", id); }
PS4_REGISTER_NID("t7b6dmpQNiI", "sceNpTusPollAsync", sceNpTusPollAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetData(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetData>("sceNpTusSetData", id); }
PS4_REGISTER_NID("4NrufkNCkiE", "sceNpTusSetData", sceNpTusSetData);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetDataA(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetDataA>("sceNpTusSetDataA", id); }
PS4_REGISTER_NID("VzxN3tOouj8", "sceNpTusSetDataA", sceNpTusSetDataA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetDataAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetDataAsync>("sceNpTusSetDataAsync", id); }
PS4_REGISTER_NID("G68xdfQuiyU", "sceNpTusSetDataAsync", sceNpTusSetDataAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetDataAVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetDataAVUser>("sceNpTusSetDataAVUser", id); }
PS4_REGISTER_NID("kbWqOt3QjKU", "sceNpTusSetDataAVUser", sceNpTusSetDataAVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetDataVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetDataVUser>("sceNpTusSetDataVUser", id); }
PS4_REGISTER_NID("+RhzSuuXwxo", "sceNpTusSetDataVUser", sceNpTusSetDataVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetDataVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetDataVUserAsync>("sceNpTusSetDataVUserAsync", id); }
PS4_REGISTER_NID("E4BCVfx-YfM", "sceNpTusSetDataVUserAsync", sceNpTusSetDataVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetMultiSlotVariable(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetMultiSlotVariable>("sceNpTusSetMultiSlotVariable", id); }
PS4_REGISTER_NID("c6aYoa47YgI", "sceNpTusSetMultiSlotVariable", sceNpTusSetMultiSlotVariable);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetMultiSlotVariableA(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetMultiSlotVariableA>("sceNpTusSetMultiSlotVariableA", id); }
PS4_REGISTER_NID("cf-WMA0jYCc", "sceNpTusSetMultiSlotVariableA", sceNpTusSetMultiSlotVariableA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetMultiSlotVariableAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetMultiSlotVariableAsync>("sceNpTusSetMultiSlotVariableAsync", id); }
PS4_REGISTER_NID("5J9GGMludxY", "sceNpTusSetMultiSlotVariableAsync", sceNpTusSetMultiSlotVariableAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetMultiSlotVariableVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetMultiSlotVariableVUser>("sceNpTusSetMultiSlotVariableVUser", id); }
PS4_REGISTER_NID("1Cz0hTJFyh4", "sceNpTusSetMultiSlotVariableVUser", sceNpTusSetMultiSlotVariableVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetMultiSlotVariableVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetMultiSlotVariableVUserAsync>("sceNpTusSetMultiSlotVariableVUserAsync", id); }
PS4_REGISTER_NID("CJAxTxQdwHM", "sceNpTusSetMultiSlotVariableVUserAsync", sceNpTusSetMultiSlotVariableVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusSetTimeout(int32_t id) { return ps4::guest_call<&tus::sceNpTusSetTimeout>("sceNpTusSetTimeout", id); }
PS4_REGISTER_NID("KMlHj+tgfdQ", "sceNpTusSetTimeout", sceNpTusSetTimeout);
PS4_API int32_t PS4_SYSV_ABI sceNpTusTryAndSetVariable(int32_t id) { return ps4::guest_call<&tus::sceNpTusTryAndSetVariable>("sceNpTusTryAndSetVariable", id); }
PS4_REGISTER_NID("ukC55HsotJ4", "sceNpTusTryAndSetVariable", sceNpTusTryAndSetVariable);
PS4_API int32_t PS4_SYSV_ABI sceNpTusTryAndSetVariableA(int32_t id) { return ps4::guest_call<&tus::sceNpTusTryAndSetVariableA>("sceNpTusTryAndSetVariableA", id); }
PS4_REGISTER_NID("0up4MP1wNtc", "sceNpTusTryAndSetVariableA", sceNpTusTryAndSetVariableA);
PS4_API int32_t PS4_SYSV_ABI sceNpTusTryAndSetVariableAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusTryAndSetVariableAsync>("sceNpTusTryAndSetVariableAsync", id); }
PS4_REGISTER_NID("xQfR51i4kck", "sceNpTusTryAndSetVariableAsync", sceNpTusTryAndSetVariableAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusTryAndSetVariableAVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusTryAndSetVariableAVUser>("sceNpTusTryAndSetVariableAVUser", id); }
PS4_REGISTER_NID("oGIcxlUabSA", "sceNpTusTryAndSetVariableAVUser", sceNpTusTryAndSetVariableAVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusTryAndSetVariableForCrossSave(int32_t id) { return ps4::guest_call<&tus::sceNpTusTryAndSetVariableForCrossSave>("sceNpTusTryAndSetVariableForCrossSave", id); }
PS4_REGISTER_NID("MGvSJEHwyL8", "sceNpTusTryAndSetVariableForCrossSave", sceNpTusTryAndSetVariableForCrossSave);
PS4_API int32_t PS4_SYSV_ABI sceNpTusTryAndSetVariableForCrossSaveVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusTryAndSetVariableForCrossSaveVUser>("sceNpTusTryAndSetVariableForCrossSaveVUser", id); }
PS4_REGISTER_NID("fcCwKpi4CbU", "sceNpTusTryAndSetVariableForCrossSaveVUser", sceNpTusTryAndSetVariableForCrossSaveVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusTryAndSetVariableVUser(int32_t id) { return ps4::guest_call<&tus::sceNpTusTryAndSetVariableVUser>("sceNpTusTryAndSetVariableVUser", id); }
PS4_REGISTER_NID("ZbitD262GhY", "sceNpTusTryAndSetVariableVUser", sceNpTusTryAndSetVariableVUser);
PS4_API int32_t PS4_SYSV_ABI sceNpTusTryAndSetVariableVUserAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusTryAndSetVariableVUserAsync>("sceNpTusTryAndSetVariableVUserAsync", id); }
PS4_REGISTER_NID("trZ6QGW6jHs", "sceNpTusTryAndSetVariableVUserAsync", sceNpTusTryAndSetVariableVUserAsync);
PS4_API int32_t PS4_SYSV_ABI sceNpTusWaitAsync(int32_t id) { return ps4::guest_call<&tus::sceNpTusWaitAsync>("sceNpTusWaitAsync", id); }
PS4_REGISTER_NID("hYPJFWzFPjA", "sceNpTusWaitAsync", sceNpTusWaitAsync);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpTus)
