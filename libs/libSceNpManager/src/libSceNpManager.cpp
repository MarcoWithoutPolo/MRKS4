// libSceNpManager: hand-written functions. Generated stubs live in libSceNpManager_stubs.gen.cpp.

#include "ps4/libSceNpManager.h"

#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <mutex>
#include <set>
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
    std::map<int32_t, bool> requests;  // id -> aborted
    int32_t next_request = 1;
    struct InGameMessageContext {
        uint64_t pool_size = 0;
        std::set<int32_t> handles;
        std::pair<void*, void*> receive_callback{nullptr, nullptr};
    };
    std::map<int32_t, InGameMessageContext> igm_contexts;
    int32_t next_igm_context = 1;
    int32_t next_igm_handle = 1;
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

int32_t sceNpCheckCallbackForLib() { return PS4_OK; }  // nothing changes offline: no events

int32_t sceNpRegisterStateCallback(NpCallback callback, void* arg) {
    return register_callback("sceNpRegisterStateCallback", callback, arg);
}

int32_t sceNpRegisterGamePresenceCallback(NpCallback callback, void* arg) {
    return register_callback("sceNpRegisterGamePresenceCallback", callback, arg);
}

int32_t sceNpRegisterStateCallbackForToolkit(NpCallback callback, void* arg) {
    return register_callback("sceNpRegisterStateCallbackForToolkit", callback, arg);
}

namespace {
int32_t unregister_callback(int32_t callback_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.callbacks.erase(callback_id) != 0 ? PS4_OK : kErrorCallbackNotRegistered;
}

// The request's state: 0, kErrorRequestNotFound or kErrorAborted.
int32_t check_request(int32_t request_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.requests.find(request_id);
    if (it == s.requests.end()) return kErrorRequestNotFound;
    return it->second ? kErrorAborted : PS4_OK;
}

// What PSN would answer for a local user id: nobody has an account.
int32_t no_account(int32_t user_id) {
    return user_id == libSceUserService::kUserId ? kErrorNotSignedUp : kErrorUserNotFound;
}
}  // namespace

int32_t sceNpUnregisterStateCallback(int32_t callback_id) { return unregister_callback(callback_id); }
int32_t sceNpUnregisterStateCallbackForToolkit(int32_t callback_id) { return unregister_callback(callback_id); }

int32_t sceNpCreateRequest() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const int32_t id = s.next_request++;
    s.requests.emplace(id, false);
    return id;
}

int32_t sceNpDeleteRequest(int32_t request_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.requests.erase(request_id) != 0 ? PS4_OK : kErrorRequestNotFound;
}

int32_t sceNpAbortRequest(int32_t request_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.requests.find(request_id);
    if (it == s.requests.end()) return kErrorRequestNotFound;
    it->second = true;
    return PS4_OK;
}

int32_t sceNpSetTimeout(int32_t request_id, int32_t /*resolve_timeout*/, int32_t /*resolve_retry*/,
                        int32_t /*connect_timeout*/, int32_t /*send_timeout*/, int32_t /*receive_timeout*/) {
    // Nothing connects, so the values have no effect; only the request is checked.
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.requests.count(request_id) != 0 ? PS4_OK : kErrorRequestNotFound;
}

std::size_t live_requests() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.requests.size();
}

int32_t sceNpCheckNpAvailabilityA(int32_t request_id, int32_t user_id) {
    if (const int32_t r = check_request(request_id); r != PS4_OK) return r;
    return no_account(user_id);
}

int32_t sceNpCheckNpAvailability(int32_t request_id, const NpOnlineId* online_id) {
    if (const int32_t r = check_request(request_id); r != PS4_OK) return r;
    return online_id == nullptr ? kErrorInvalidArgument : kErrorUserNotFound;
}

int32_t sceNpCheckPlus(int32_t request_id, const CheckPlusParameter* param, void* result) {
    if (const int32_t r = check_request(request_id); r != PS4_OK) return r;
    if (param == nullptr || result == nullptr) return kErrorInvalidArgument;
    return no_account(param->user_id);
}

int32_t sceNpGetAccountIdA(int32_t user_id, uint64_t* account_id) {
    return account_id == nullptr ? kErrorInvalidArgument : no_account(user_id);
}
int32_t sceNpGetAccountCountryA(int32_t user_id, void* country) {
    return country == nullptr ? kErrorInvalidArgument : no_account(user_id);
}
int32_t sceNpGetAccountDateOfBirthA(int32_t user_id, void* date_of_birth) {
    return date_of_birth == nullptr ? kErrorInvalidArgument : no_account(user_id);
}
int32_t sceNpGetAccountLanguageA(int32_t user_id, void* language) {
    return language == nullptr ? kErrorInvalidArgument : no_account(user_id);
}
int32_t sceNpGetGamePresenceStatusA(int32_t user_id, int32_t* status) {
    return status == nullptr ? kErrorInvalidArgument : no_account(user_id);
}
int32_t sceNpGetNpId(int32_t user_id, void* np_id) {
    return np_id == nullptr ? kErrorInvalidArgument : no_account(user_id);
}

int32_t sceNpGetAccountId(const NpOnlineId* online_id, uint64_t* account_id) {
    return online_id == nullptr || account_id == nullptr ? kErrorInvalidArgument : kErrorUserNotFound;
}
int32_t sceNpGetAccountCountry(const NpOnlineId* online_id, void* country) {
    return online_id == nullptr || country == nullptr ? kErrorInvalidArgument : kErrorUserNotFound;
}
int32_t sceNpGetAccountDateOfBirth(const NpOnlineId* online_id, void* date_of_birth) {
    return online_id == nullptr || date_of_birth == nullptr ? kErrorInvalidArgument : kErrorUserNotFound;
}
int32_t sceNpGetAccountLanguage(const NpOnlineId* online_id, void* language) {
    return online_id == nullptr || language == nullptr ? kErrorInvalidArgument : kErrorUserNotFound;
}
int32_t sceNpGetGamePresenceStatus(const NpOnlineId* online_id, int32_t* status) {
    return online_id == nullptr || status == nullptr ? kErrorInvalidArgument : kErrorUserNotFound;
}

int32_t sceNpGetUserIdByAccountId(uint64_t /*account_id*/, int32_t* user_id) {
    return user_id == nullptr ? kErrorInvalidArgument : kErrorUserNotFound;
}

int32_t sceNpInGameMessageInitialize(uint64_t pool_size, const void* /*option*/) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const int32_t id = s.next_igm_context++;
    s.igm_contexts[id].pool_size = pool_size;
    return id;
}

int32_t sceNpInGameMessageTerminate(int32_t lib_context_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.igm_contexts.erase(lib_context_id) != 0 ? PS4_OK : kErrorIgmLibContextNotFound;
}

int64_t in_game_message_pool_size(int32_t lib_context_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.igm_contexts.find(lib_context_id);
    return it == s.igm_contexts.end() ? -1 : static_cast<int64_t>(it->second.pool_size);
}

int32_t sceNpInGameMessageCreateHandle(int32_t lib_context_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.igm_contexts.find(lib_context_id);
    if (it == s.igm_contexts.end()) return kErrorIgmLibContextNotFound;
    const int32_t id = s.next_igm_handle++;
    it->second.handles.insert(id);
    return id;
}

int32_t sceNpInGameMessageDeleteHandle(int32_t lib_context_id, int32_t handle_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.igm_contexts.find(lib_context_id);
    if (it == s.igm_contexts.end()) return kErrorIgmLibContextNotFound;
    return it->second.handles.erase(handle_id) != 0 ? PS4_OK : kErrorIgmHandleNotFound;
}

int32_t sceNpInGameMessageAbortHandle(int32_t lib_context_id, int32_t handle_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.igm_contexts.find(lib_context_id);
    if (it == s.igm_contexts.end()) return kErrorIgmLibContextNotFound;
    return it->second.handles.count(handle_id) != 0 ? PS4_OK : kErrorIgmHandleNotFound;
}

int32_t sceNpInGameMessagePrepareA(int32_t lib_context_id, int32_t handle_id, const void* /*reserved*/,
                                   NpCallback callback, void* arg) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.igm_contexts.find(lib_context_id);
    if (it == s.igm_contexts.end()) return kErrorIgmLibContextNotFound;
    if (it->second.handles.count(handle_id) == 0) return kErrorIgmHandleNotFound;
    if (callback == nullptr) return kErrorIgmInvalidArgument;
    it->second.receive_callback = {callback, arg};
    return PS4_OK;
}

int32_t sceNpInGameMessageSendDataA(int32_t lib_context_id) {
    if (in_game_message_pool_size(lib_context_id) < 0) return kErrorIgmLibContextNotFound;
    return kErrorIgmNotSignedIn;  // no PSN account
}

int32_t sceNpInGameMessageGetMemoryPoolStatistics(int32_t lib_context_id, void* stats) {
    if (in_game_message_pool_size(lib_context_id) < 0) return kErrorIgmLibContextNotFound;
    if (stats == nullptr) return kErrorIgmInvalidArgument;
    PS4_UNIMPLEMENTED("libSceNpManager", "sceNpInGameMessageGetMemoryPoolStatistics (statistics layout)",
                      "Ubv+fP58W1U");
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

PS4_API int32_t PS4_SYSV_ABI sceNpCheckCallbackForLib(void) {
    return ps4::guest_call<&np::sceNpCheckCallbackForLib>("sceNpCheckCallbackForLib");
}
PS4_REGISTER_NID("JELHf4xPufo", "sceNpCheckCallbackForLib", sceNpCheckCallbackForLib);

PS4_API int32_t PS4_SYSV_ABI sceNpRegisterStateCallback(np::NpCallback callback, void* arg) {
    return ps4::guest_call<&np::sceNpRegisterStateCallback>("sceNpRegisterStateCallback", callback, arg);
}
PS4_REGISTER_NID("VfRSmPmj8Q8", "sceNpRegisterStateCallback", sceNpRegisterStateCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpRegisterGamePresenceCallback(np::NpCallback callback, void* arg) {
    return ps4::guest_call<&np::sceNpRegisterGamePresenceCallback>("sceNpRegisterGamePresenceCallback", callback, arg);
}
PS4_REGISTER_NID("uFJpaKNBAj4", "sceNpRegisterGamePresenceCallback", sceNpRegisterGamePresenceCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpRegisterStateCallbackForToolkit(np::NpCallback callback, void* arg) {
    return ps4::guest_call<&np::sceNpRegisterStateCallbackForToolkit>("sceNpRegisterStateCallbackForToolkit", callback, arg);
}
PS4_REGISTER_NID("0c7HbXRKUt4", "sceNpRegisterStateCallbackForToolkit", sceNpRegisterStateCallbackForToolkit);

PS4_API int32_t PS4_SYSV_ABI sceNpUnregisterStateCallback(int32_t callback_id) {
    return ps4::guest_call<&np::sceNpUnregisterStateCallback>("sceNpUnregisterStateCallback", callback_id);
}
PS4_REGISTER_NID("mjjTXh+NHWY", "sceNpUnregisterStateCallback", sceNpUnregisterStateCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpUnregisterStateCallbackForToolkit(int32_t callback_id) {
    return ps4::guest_call<&np::sceNpUnregisterStateCallbackForToolkit>("sceNpUnregisterStateCallbackForToolkit", callback_id);
}
PS4_REGISTER_NID("YIvqqvJyjEc", "sceNpUnregisterStateCallbackForToolkit", sceNpUnregisterStateCallbackForToolkit);

PS4_API int32_t PS4_SYSV_ABI sceNpCreateRequest(void) {
    return ps4::guest_call<&np::sceNpCreateRequest>("sceNpCreateRequest");
}
PS4_REGISTER_NID("GpLQDNKICac", "sceNpCreateRequest", sceNpCreateRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpDeleteRequest(int32_t request_id) {
    return ps4::guest_call<&np::sceNpDeleteRequest>("sceNpDeleteRequest", request_id);
}
PS4_REGISTER_NID("S7QTn72PrDw", "sceNpDeleteRequest", sceNpDeleteRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpAbortRequest(int32_t request_id) {
    return ps4::guest_call<&np::sceNpAbortRequest>("sceNpAbortRequest", request_id);
}
PS4_REGISTER_NID("OzKvTvg3ZYU", "sceNpAbortRequest", sceNpAbortRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpSetTimeout(int32_t request_id, int32_t resolve_timeout, int32_t resolve_retry, int32_t connect_timeout, int32_t send_timeout, int32_t receive_timeout) {
    return ps4::guest_call<&np::sceNpSetTimeout>("sceNpSetTimeout", request_id, resolve_timeout, resolve_retry, connect_timeout, send_timeout, receive_timeout);
}
PS4_REGISTER_NID("-QglDeRr8D8", "sceNpSetTimeout", sceNpSetTimeout);

PS4_API int32_t PS4_SYSV_ABI sceNpCheckNpAvailabilityA(int32_t request_id, int32_t user_id) {
    return ps4::guest_call<&np::sceNpCheckNpAvailabilityA>("sceNpCheckNpAvailabilityA", request_id, user_id);
}
PS4_REGISTER_NID("8Z2Jc5GvGDI", "sceNpCheckNpAvailabilityA", sceNpCheckNpAvailabilityA);

PS4_API int32_t PS4_SYSV_ABI sceNpCheckNpAvailability(int32_t request_id, const np::NpOnlineId* online_id) {
    return ps4::guest_call<&np::sceNpCheckNpAvailability>("sceNpCheckNpAvailability", request_id, online_id);
}
PS4_REGISTER_NID("2rsFmlGWleQ", "sceNpCheckNpAvailability", sceNpCheckNpAvailability);

PS4_API int32_t PS4_SYSV_ABI sceNpCheckPlus(int32_t request_id, const np::CheckPlusParameter* param, void* result) {
    return ps4::guest_call<&np::sceNpCheckPlus>("sceNpCheckPlus", request_id, param, result);
}
PS4_REGISTER_NID("r6MyYJkryz8", "sceNpCheckPlus", sceNpCheckPlus);

PS4_API int32_t PS4_SYSV_ABI sceNpGetAccountIdA(int32_t user_id, uint64_t* account_id) {
    return ps4::guest_call<&np::sceNpGetAccountIdA>("sceNpGetAccountIdA", user_id, account_id);
}
PS4_REGISTER_NID("rbknaUjpqWo", "sceNpGetAccountIdA", sceNpGetAccountIdA);

PS4_API int32_t PS4_SYSV_ABI sceNpGetAccountCountryA(int32_t user_id, void* country) {
    return ps4::guest_call<&np::sceNpGetAccountCountryA>("sceNpGetAccountCountryA", user_id, country);
}
PS4_REGISTER_NID("JT+t00a3TxA", "sceNpGetAccountCountryA", sceNpGetAccountCountryA);

PS4_API int32_t PS4_SYSV_ABI sceNpGetAccountDateOfBirthA(int32_t user_id, void* date_of_birth) {
    return ps4::guest_call<&np::sceNpGetAccountDateOfBirthA>("sceNpGetAccountDateOfBirthA", user_id, date_of_birth);
}
PS4_REGISTER_NID("q3M7XzBKC3s", "sceNpGetAccountDateOfBirthA", sceNpGetAccountDateOfBirthA);

PS4_API int32_t PS4_SYSV_ABI sceNpGetAccountLanguageA(int32_t user_id, void* language) {
    return ps4::guest_call<&np::sceNpGetAccountLanguageA>("sceNpGetAccountLanguageA", user_id, language);
}
PS4_REGISTER_NID("TPMbgIxvog0", "sceNpGetAccountLanguageA", sceNpGetAccountLanguageA);

PS4_API int32_t PS4_SYSV_ABI sceNpGetGamePresenceStatusA(int32_t user_id, int32_t* status) {
    return ps4::guest_call<&np::sceNpGetGamePresenceStatusA>("sceNpGetGamePresenceStatusA", user_id, status);
}
PS4_REGISTER_NID("oPO9U42YpgI", "sceNpGetGamePresenceStatusA", sceNpGetGamePresenceStatusA);

PS4_API int32_t PS4_SYSV_ABI sceNpGetNpId(int32_t user_id, void* np_id) {
    return ps4::guest_call<&np::sceNpGetNpId>("sceNpGetNpId", user_id, np_id);
}
PS4_REGISTER_NID("p-o74CnoNzY", "sceNpGetNpId", sceNpGetNpId);

PS4_API int32_t PS4_SYSV_ABI sceNpGetAccountId(const np::NpOnlineId* online_id, uint64_t* account_id) {
    return ps4::guest_call<&np::sceNpGetAccountId>("sceNpGetAccountId", online_id, account_id);
}
PS4_REGISTER_NID("a8R9-75u4iM", "sceNpGetAccountId", sceNpGetAccountId);

PS4_API int32_t PS4_SYSV_ABI sceNpGetAccountCountry(const np::NpOnlineId* online_id, void* country) {
    return ps4::guest_call<&np::sceNpGetAccountCountry>("sceNpGetAccountCountry", online_id, country);
}
PS4_REGISTER_NID("Ghz9iWDUtC4", "sceNpGetAccountCountry", sceNpGetAccountCountry);

PS4_API int32_t PS4_SYSV_ABI sceNpGetAccountDateOfBirth(const np::NpOnlineId* online_id, void* date_of_birth) {
    return ps4::guest_call<&np::sceNpGetAccountDateOfBirth>("sceNpGetAccountDateOfBirth", online_id, date_of_birth);
}
PS4_REGISTER_NID("8VBTeRf1ZwI", "sceNpGetAccountDateOfBirth", sceNpGetAccountDateOfBirth);

PS4_API int32_t PS4_SYSV_ABI sceNpGetAccountLanguage(const np::NpOnlineId* online_id, void* language) {
    return ps4::guest_call<&np::sceNpGetAccountLanguage>("sceNpGetAccountLanguage", online_id, language);
}
PS4_REGISTER_NID("KZ1Mj9yEGYc", "sceNpGetAccountLanguage", sceNpGetAccountLanguage);

PS4_API int32_t PS4_SYSV_ABI sceNpGetGamePresenceStatus(const np::NpOnlineId* online_id, int32_t* status) {
    return ps4::guest_call<&np::sceNpGetGamePresenceStatus>("sceNpGetGamePresenceStatus", online_id, status);
}
PS4_REGISTER_NID("IPb1hd1wAGc", "sceNpGetGamePresenceStatus", sceNpGetGamePresenceStatus);

PS4_API int32_t PS4_SYSV_ABI sceNpGetUserIdByAccountId(uint64_t account_id, int32_t* user_id) {
    return ps4::guest_call<&np::sceNpGetUserIdByAccountId>("sceNpGetUserIdByAccountId", account_id, user_id);
}
PS4_REGISTER_NID("VgYczPGB5ss", "sceNpGetUserIdByAccountId", sceNpGetUserIdByAccountId);

PS4_API int32_t PS4_SYSV_ABI sceNpInGameMessageInitialize(uint64_t pool_size, const void* option) {
    return ps4::guest_call<&np::sceNpInGameMessageInitialize>("sceNpInGameMessageInitialize", pool_size, option);
}
PS4_REGISTER_NID("GFhVUpRmbHE", "sceNpInGameMessageInitialize", sceNpInGameMessageInitialize);

PS4_API int32_t PS4_SYSV_ABI sceNpInGameMessageTerminate(int32_t lib_context_id) {
    return ps4::guest_call<&np::sceNpInGameMessageTerminate>("sceNpInGameMessageTerminate", lib_context_id);
}
PS4_REGISTER_NID("bMG3cVmUmuk", "sceNpInGameMessageTerminate", sceNpInGameMessageTerminate);

PS4_API int32_t PS4_SYSV_ABI sceNpInGameMessageCreateHandle(int32_t lib_context_id) {
    return ps4::guest_call<&np::sceNpInGameMessageCreateHandle>("sceNpInGameMessageCreateHandle", lib_context_id);
}
PS4_REGISTER_NID("s4UEa5iBJdc", "sceNpInGameMessageCreateHandle", sceNpInGameMessageCreateHandle);

PS4_API int32_t PS4_SYSV_ABI sceNpInGameMessageDeleteHandle(int32_t lib_context_id, int32_t handle_id) {
    return ps4::guest_call<&np::sceNpInGameMessageDeleteHandle>("sceNpInGameMessageDeleteHandle", lib_context_id, handle_id);
}
PS4_REGISTER_NID("+anuSx2avHQ", "sceNpInGameMessageDeleteHandle", sceNpInGameMessageDeleteHandle);

PS4_API int32_t PS4_SYSV_ABI sceNpInGameMessageAbortHandle(int32_t lib_context_id, int32_t handle_id) {
    return ps4::guest_call<&np::sceNpInGameMessageAbortHandle>("sceNpInGameMessageAbortHandle", lib_context_id, handle_id);
}
PS4_REGISTER_NID("BdykpTwq2bs", "sceNpInGameMessageAbortHandle", sceNpInGameMessageAbortHandle);

PS4_API int32_t PS4_SYSV_ABI sceNpInGameMessagePrepareA(int32_t lib_context_id, int32_t handle_id, const void* reserved, np::NpCallback callback, void* arg) {
    return ps4::guest_call<&np::sceNpInGameMessagePrepareA>("sceNpInGameMessagePrepareA", lib_context_id, handle_id, reserved, callback, arg);
}
PS4_REGISTER_NID("IkL62FMpIpo", "sceNpInGameMessagePrepareA", sceNpInGameMessagePrepareA);

PS4_API int32_t PS4_SYSV_ABI sceNpInGameMessageSendDataA(int32_t lib_context_id) {
    return ps4::guest_call<&np::sceNpInGameMessageSendDataA>("sceNpInGameMessageSendDataA", lib_context_id);
}
PS4_REGISTER_NID("PQDFxcnqxtw", "sceNpInGameMessageSendDataA", sceNpInGameMessageSendDataA);

PS4_API int32_t PS4_SYSV_ABI sceNpInGameMessageGetMemoryPoolStatistics(int32_t lib_context_id, void* stats) {
    return ps4::guest_call<&np::sceNpInGameMessageGetMemoryPoolStatistics>("sceNpInGameMessageGetMemoryPoolStatistics", lib_context_id, stats);
}
PS4_REGISTER_NID("Ubv+fP58W1U", "sceNpInGameMessageGetMemoryPoolStatistics", sceNpInGameMessageGetMemoryPoolStatistics);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpManager)
