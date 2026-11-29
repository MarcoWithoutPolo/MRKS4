// libSceNpAuth: hand-written functions. Generated stubs live in libSceNpAuth_stubs.gen.cpp.

#include "ps4/libSceNpAuth.h"

#include <map>
#include <mutex>

#include "ps4/libSceUserService.h"

namespace {

namespace auth = ps4::libSceNpAuth;

struct Request {
    bool aborted = false;
    auth::Timeouts timeouts{};
};

struct State {
    std::mutex lock;
    std::map<int32_t, Request> requests;
    int32_t next_id = 1;
};

State& state() {
    static State s;
    return s;
}

// The request's state for a code / token call: 0, kErrorRequestNotFound or kErrorAborted.
int32_t check_request(int32_t request_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.requests.find(request_id);
    if (it == s.requests.end()) return auth::kErrorRequestNotFound;
    return it->second.aborted ? auth::kErrorAborted : PS4_OK;
}

// What PSN would answer for `user_id`: nobody has an account.
int32_t no_account(int32_t user_id) {
    return user_id == ps4::libSceUserService::kUserId ? auth::kErrorNotSignedUp : auth::kErrorUserNotFound;
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpAuth {

int32_t sceNpAuthCreateRequest() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const int32_t id = s.next_id++;
    s.requests.emplace(id, Request{});
    return id;
}

int32_t sceNpAuthDeleteRequest(int32_t request_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.requests.erase(request_id) != 0 ? PS4_OK : kErrorRequestNotFound;
}

int32_t sceNpAuthAbortRequest(int32_t request_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.requests.find(request_id);
    if (it == s.requests.end()) return kErrorRequestNotFound;
    it->second.aborted = true;
    return PS4_OK;
}

int32_t sceNpAuthSetTimeout(int32_t request_id, int32_t resolve_timeout, int32_t resolve_retry,
                            int32_t connect_timeout, int32_t send_timeout, int32_t receive_timeout) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.requests.find(request_id);
    if (it == s.requests.end()) return kErrorRequestNotFound;
    it->second.timeouts = {resolve_timeout, resolve_retry, connect_timeout, send_timeout, receive_timeout};
    return PS4_OK;
}

bool request_timeouts(int32_t request_id, Timeouts* out) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.requests.find(request_id);
    if (it == s.requests.end()) return false;
    if (out != nullptr) *out = it->second.timeouts;
    return true;
}

std::size_t live_requests() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.requests.size();
}

int32_t sceNpAuthGetAuthorizationCodeA(int32_t request_id, const GetAuthorizationCodeParameterA* param,
                                       void* auth_code, int32_t* issuer_id) {
    if (const int32_t r = check_request(request_id); r != PS4_OK) return r;
    if (param == nullptr || auth_code == nullptr || issuer_id == nullptr) return kErrorInvalidArgument;
    if (param->size != sizeof(GetAuthorizationCodeParameterA)) return kErrorInvalidSize;
    return no_account(param->user_id);
}

int32_t sceNpAuthGetIdTokenA(int32_t request_id, const GetIdTokenParameterA* param, void* id_token) {
    if (const int32_t r = check_request(request_id); r != PS4_OK) return r;
    if (param == nullptr || id_token == nullptr) return kErrorInvalidArgument;
    if (param->size != sizeof(GetIdTokenParameterA)) return kErrorInvalidSize;
    return no_account(param->user_id);
}

int32_t sceNpAuthGetAuthorizationCode(int32_t request_id, const void* np_id) {
    if (const int32_t r = check_request(request_id); r != PS4_OK) return r;
    if (np_id == nullptr) return kErrorInvalidArgument;
    return kErrorNotSignedUp;  // the signed-in user named by np_id: nobody is signed in
}

}  // namespace ps4::libSceNpAuth

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpAuthCreateRequest() {
    return ps4::guest_call<&auth::sceNpAuthCreateRequest>("sceNpAuthCreateRequest");
}
PS4_REGISTER_NID("6bwFkosYRQg", "sceNpAuthCreateRequest", sceNpAuthCreateRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpAuthDeleteRequest(int32_t request_id) {
    return ps4::guest_call<&auth::sceNpAuthDeleteRequest>("sceNpAuthDeleteRequest", request_id);
}
PS4_REGISTER_NID("H8wG9Bk-nPc", "sceNpAuthDeleteRequest", sceNpAuthDeleteRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpAuthAbortRequest(int32_t request_id) {
    return ps4::guest_call<&auth::sceNpAuthAbortRequest>("sceNpAuthAbortRequest", request_id);
}
PS4_REGISTER_NID("cE7wIsqXdZ8", "sceNpAuthAbortRequest", sceNpAuthAbortRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpAuthSetTimeout(int32_t request_id, int32_t resolve_timeout, int32_t resolve_retry,
                                                 int32_t connect_timeout, int32_t send_timeout,
                                                 int32_t receive_timeout) {
    return ps4::guest_call<&auth::sceNpAuthSetTimeout>("sceNpAuthSetTimeout", request_id, resolve_timeout,
                                                       resolve_retry, connect_timeout, send_timeout, receive_timeout);
}
PS4_REGISTER_NID("PM3IZCw-7m0", "sceNpAuthSetTimeout", sceNpAuthSetTimeout);

PS4_API int32_t PS4_SYSV_ABI sceNpAuthGetAuthorizationCodeA(int32_t request_id,
                                                            const auth::GetAuthorizationCodeParameterA* param,
                                                            void* auth_code, int32_t* issuer_id) {
    return ps4::guest_call<&auth::sceNpAuthGetAuthorizationCodeA>("sceNpAuthGetAuthorizationCodeA", request_id, param,
                                                                  auth_code, issuer_id);
}
PS4_REGISTER_NID("qAUXQ9GdWp8", "sceNpAuthGetAuthorizationCodeA", sceNpAuthGetAuthorizationCodeA);

PS4_API int32_t PS4_SYSV_ABI sceNpAuthGetIdTokenA(int32_t request_id, const auth::GetIdTokenParameterA* param,
                                                  void* id_token) {
    return ps4::guest_call<&auth::sceNpAuthGetIdTokenA>("sceNpAuthGetIdTokenA", request_id, param, id_token);
}
PS4_REGISTER_NID("CocbHVIKPE8", "sceNpAuthGetIdTokenA", sceNpAuthGetIdTokenA);

PS4_API int32_t PS4_SYSV_ABI sceNpAuthGetAuthorizationCode(int32_t request_id, const void* np_id) {
    return ps4::guest_call<&auth::sceNpAuthGetAuthorizationCode>("sceNpAuthGetAuthorizationCode", request_id, np_id);
}
PS4_REGISTER_NID("KxGkOrQJTqY", "sceNpAuthGetAuthorizationCode", sceNpAuthGetAuthorizationCode);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpAuth)
