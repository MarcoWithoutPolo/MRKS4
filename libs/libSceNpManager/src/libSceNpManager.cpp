// libSceNpManager: hand-written functions. Generated stubs live in libSceNpManager_stubs.gen.cpp.

#include "ps4/libSceNpManager.h"

#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <mutex>
#include <stdexcept>

#include "ps4/libSceUserService.h"

namespace {

struct State {
    std::mutex lock;
    std::string title_id;
    int32_t default_age = -1;
    int32_t country_count = 0;
    std::map<int32_t, std::pair<void*, void*>> callbacks;  // id -> (callback, arg)
    int32_t next_callback = 1;
};

State& state() {
    static State s;
    return s;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpManager {

int32_t sceNpSetNpTitleId(const NpTitleId* title_id, const NpTitleSecret* secret) {
    if (title_id == nullptr || secret == nullptr) {
        throw std::invalid_argument("sceNpSetNpTitleId: null title id or secret");
    }
    const void* nul = std::memchr(title_id->id, '\0', sizeof title_id->id);
    if (nul == nullptr) throw std::invalid_argument("sceNpSetNpTitleId: title id is not NUL-terminated");
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.title_id.assign(title_id->id, static_cast<const char*>(nul));
    return PS4_OK;
}

std::string np_title_id() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.title_id;
}

int32_t sceNpSetContentRestriction(const ContentRestriction* restriction) {
    if (restriction == nullptr) throw std::invalid_argument("sceNpSetContentRestriction: null restriction");
    if (restriction->size != sizeof(ContentRestriction)) {
        throw std::invalid_argument("sceNpSetContentRestriction: structure size " + std::to_string(restriction->size));
    }
    if (restriction->country_count < 0 || (restriction->country_count > 0 && restriction->countries == nullptr)) {
        throw std::invalid_argument("sceNpSetContentRestriction: " + std::to_string(restriction->country_count) +
                                    " country ratings without a list");
    }
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    s.default_age = restriction->default_age;
    s.country_count = restriction->country_count;
    return PS4_OK;
}

int32_t content_default_age() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.default_age;
}

int32_t sceNpGetState(int32_t user_id, int32_t* out) {
    if (out == nullptr) throw std::invalid_argument("sceNpGetState: null state");
    if (user_id != libSceUserService::kUserId) {
        throw std::invalid_argument("sceNpGetState: user " + std::to_string(user_id) + " is not logged in");
    }
    *out = kStateSignedOut;
    return PS4_OK;
}

int32_t sceNpGetOnlineId(int32_t user_id, NpOnlineId* online_id) {
    if (online_id == nullptr) return kErrorInvalidArgument;
    if (user_id != libSceUserService::kUserId) return kErrorUserNotFound;
    return kErrorNotSignedUp;  // no PSN account: no online ID
}

namespace {
int32_t register_callback(const char* fn, NpCallback callback, void* arg) {
    if (callback == nullptr) throw std::invalid_argument(std::string(fn) + ": null callback");
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const int32_t id = s.next_callback++;
    s.callbacks.emplace(id, std::make_pair(callback, arg));
    return id;
}
}  // namespace

int32_t sceNpRegisterStateCallbackA(NpCallback callback, void* arg) {
    return register_callback("sceNpRegisterStateCallbackA", callback, arg);
}

int32_t sceNpRegisterGamePresenceCallbackA(NpCallback callback, void* arg) {
    return register_callback("sceNpRegisterGamePresenceCallbackA", callback, arg);
}

int32_t sceNpCheckCallback() { return PS4_OK; }  // nothing changes offline: no events

std::size_t registered_callbacks() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.callbacks.size();
}

}  // namespace ps4::libSceNpManager

// ---- Guest entry points -------------------------------------------------------
namespace np = ps4::libSceNpManager;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpSetNpTitleId(const np::NpTitleId* title_id, const np::NpTitleSecret* secret) {
    return ps4::guest_call<&np::sceNpSetNpTitleId>("sceNpSetNpTitleId", title_id, secret);
}
PS4_REGISTER_NID("Ec63y59l9tw", "sceNpSetNpTitleId", sceNpSetNpTitleId);

PS4_API int32_t PS4_SYSV_ABI sceNpSetContentRestriction(const np::ContentRestriction* restriction) {
    return ps4::guest_call<&np::sceNpSetContentRestriction>("sceNpSetContentRestriction", restriction);
}
PS4_REGISTER_NID("A2CQ3kgSopQ", "sceNpSetContentRestriction", sceNpSetContentRestriction);

PS4_API int32_t PS4_SYSV_ABI sceNpGetState(int32_t user_id, int32_t* out) {
    return ps4::guest_call<&np::sceNpGetState>("sceNpGetState", user_id, out);
}
PS4_REGISTER_NID("eQH7nWPcAgc", "sceNpGetState", sceNpGetState);

PS4_API int32_t PS4_SYSV_ABI sceNpGetOnlineId(int32_t user_id, np::NpOnlineId* online_id) {
    return ps4::guest_call<&np::sceNpGetOnlineId>("sceNpGetOnlineId", user_id, online_id);
}
PS4_REGISTER_NID("XDncXQIJUSk", "sceNpGetOnlineId", sceNpGetOnlineId);

PS4_API int32_t PS4_SYSV_ABI sceNpRegisterStateCallbackA(np::NpCallback callback, void* arg) {
    return ps4::guest_call<&np::sceNpRegisterStateCallbackA>("sceNpRegisterStateCallbackA", callback, arg);
}
PS4_REGISTER_NID("qQJfO8HAiaY", "sceNpRegisterStateCallbackA", sceNpRegisterStateCallbackA);

PS4_API int32_t PS4_SYSV_ABI sceNpRegisterGamePresenceCallbackA(np::NpCallback callback, void* arg) {
    return ps4::guest_call<&np::sceNpRegisterGamePresenceCallbackA>("sceNpRegisterGamePresenceCallbackA", callback,
                                                                    arg);
}
PS4_REGISTER_NID("KswxLxk4c1Y", "sceNpRegisterGamePresenceCallbackA", sceNpRegisterGamePresenceCallbackA);

PS4_API int32_t PS4_SYSV_ABI sceNpCheckCallback(void) {
    return ps4::guest_call<&np::sceNpCheckCallback>("sceNpCheckCallback");
}
PS4_REGISTER_NID("3Zl8BePTh9Y", "sceNpCheckCallback", sceNpCheckCallback);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpManager)
