// libSceUserService: hand-written functions. Generated stubs live in libSceUserService_stubs.gen.cpp.

#include "ps4/libSceUserService.h"

#include <atomic>
#include <cstring>

namespace {
std::atomic<bool> g_initialized{false};
}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceUserService {

int32_t sceUserServiceInitialize(const InitializeParams* /*params: may be NULL*/) {
    bool expected = false;
    return g_initialized.compare_exchange_strong(expected, true) ? PS4_OK : kErrorAlreadyInitialized;
}

int32_t sceUserServiceTerminate() {
    bool expected = true;
    return g_initialized.compare_exchange_strong(expected, false) ? PS4_OK : kErrorNotInitialized;
}

int32_t sceUserServiceGetInitialUser(int32_t* user_id) {
    if (!g_initialized.load()) return kErrorNotInitialized;
    if (user_id == nullptr) return kErrorInvalidArgument;
    *user_id = kUserId;
    return PS4_OK;
}

int32_t sceUserServiceGetLoginUserIdList(LoginUserIdList* list) {
    if (!g_initialized.load()) return kErrorNotInitialized;
    if (list == nullptr) return kErrorInvalidArgument;
    list->user_id[0] = kUserId;
    for (int i = 1; i < kMaxLoginUsers; ++i) list->user_id[i] = kUserIdInvalid;
    return PS4_OK;
}

int32_t sceUserServiceGetEvent(Event* event) {
    if (!g_initialized.load()) return kErrorNotInitialized;
    if (event == nullptr) return kErrorInvalidArgument;
    return kErrorNoEvent;
}

int32_t sceUserServiceGetUserName(int32_t user_id, char* name, size_t size) {
    static_assert(sizeof("Player") - 1 <= kMaxUserNameLength, "user name too long");
    if (!g_initialized.load()) return kErrorNotInitialized;
    if (name == nullptr || user_id == kUserIdInvalid) return kErrorInvalidArgument;
    if (user_id != kUserId) return kErrorNotLoggedIn;
    const size_t n = std::strlen(kUserName);
    if (size < n + 1) return kErrorBufferTooShort;
    std::memcpy(name, kUserName, n + 1);
    return PS4_OK;
}

}  // namespace ps4::libSceUserService

// ---- Guest entry points -------------------------------------------------------
namespace us = ps4::libSceUserService;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceUserServiceInitialize(const us::InitializeParams* params) {
    return ps4::guest_call<&us::sceUserServiceInitialize>("sceUserServiceInitialize", params);
}
PS4_REGISTER_NID("j3YMu1MVNNo", "sceUserServiceInitialize", sceUserServiceInitialize);

PS4_API int32_t PS4_SYSV_ABI sceUserServiceTerminate(void) {
    return ps4::guest_call<&us::sceUserServiceTerminate>("sceUserServiceTerminate");
}
PS4_REGISTER_NID("bwFjS+bX9mA", "sceUserServiceTerminate", sceUserServiceTerminate);

PS4_API int32_t PS4_SYSV_ABI sceUserServiceGetUserName(int32_t user_id, char* name, size_t size) {
    return ps4::guest_call<&us::sceUserServiceGetUserName>("sceUserServiceGetUserName", user_id, name, size);
}
PS4_REGISTER_NID("1xxcMiGu2fo", "sceUserServiceGetUserName", sceUserServiceGetUserName);

PS4_API int32_t PS4_SYSV_ABI sceUserServiceGetInitialUser(int32_t* user_id) {
    return ps4::guest_call<&us::sceUserServiceGetInitialUser>("sceUserServiceGetInitialUser", user_id);
}
PS4_REGISTER_NID("CdWp0oHWGr0", "sceUserServiceGetInitialUser", sceUserServiceGetInitialUser);

PS4_API int32_t PS4_SYSV_ABI sceUserServiceGetLoginUserIdList(us::LoginUserIdList* list) {
    return ps4::guest_call<&us::sceUserServiceGetLoginUserIdList>("sceUserServiceGetLoginUserIdList", list);
}
PS4_REGISTER_NID("fPhymKNvK-A", "sceUserServiceGetLoginUserIdList", sceUserServiceGetLoginUserIdList);

PS4_API int32_t PS4_SYSV_ABI sceUserServiceGetEvent(us::Event* event) {
    return ps4::guest_call<&us::sceUserServiceGetEvent>("sceUserServiceGetEvent", event);
}
PS4_REGISTER_NID("yH17Q6NWtVg", "sceUserServiceGetEvent", sceUserServiceGetEvent);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceUserService)
