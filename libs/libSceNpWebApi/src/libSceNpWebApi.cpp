// libSceNpWebApi: hand-written functions. Generated stubs live in libSceNpWebApi_stubs.gen.cpp.

#include "ps4/libSceNpWebApi.h"

#include <map>
#include <mutex>
#include <set>

#include "ps4/libSceUserService.h"

namespace {

namespace webapi = ps4::libSceNpWebApi;

struct LibContext {
    webapi::LibContextInfo info{};
    std::set<int32_t> handles;
    std::map<int32_t, uint64_t> filters;  // id -> parameter count
};

struct State {
    std::mutex lock;
    std::map<int32_t, LibContext> libs;
    int32_t next_lib = 1;
    int32_t next_handle = 1;
    int32_t next_filter = 1;
};

State& state() {
    static State s;
    return s;
}

// No user context is ever created (the user has no PSN account), so none of these exist.
int32_t no_such_user_context(int32_t /*user_context_id*/) { return webapi::kErrorUserContextNotFound; }
int32_t no_such_request(int64_t /*request_id*/) { return webapi::kErrorRequestNotFound; }

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceNpWebApi {

int32_t sceNpWebApiInitialize(int32_t http_context_id, uint64_t pool_size) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const int32_t id = s.next_lib++;
    s.libs[id].info = {http_context_id, pool_size};
    return id;
}

int32_t sceNpWebApiTerminate(int32_t lib_context_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    return s.libs.erase(lib_context_id) != 0 ? PS4_OK : kErrorLibContextNotFound;
}

bool lib_context_info(int32_t lib_context_id, LibContextInfo* out) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.libs.find(lib_context_id);
    if (it == s.libs.end()) return false;
    if (out != nullptr) *out = it->second.info;
    return true;
}

int32_t sceNpWebApiGetMemoryPoolStats(int32_t lib_context_id, void* stats) {
    if (!lib_context_info(lib_context_id, nullptr)) return kErrorLibContextNotFound;
    if (stats == nullptr) return kErrorInvalidArgument;
    PS4_UNIMPLEMENTED("libSceNpWebApi", "sceNpWebApiGetMemoryPoolStats (statistics layout)", "3OnubUs02UM");
}

int32_t sceNpWebApiCreateHandle(int32_t lib_context_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.libs.find(lib_context_id);
    if (it == s.libs.end()) return kErrorLibContextNotFound;
    const int32_t id = s.next_handle++;
    it->second.handles.insert(id);
    return id;
}

int32_t sceNpWebApiDeleteHandle(int32_t lib_context_id, int32_t handle_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.libs.find(lib_context_id);
    if (it == s.libs.end()) return kErrorLibContextNotFound;
    return it->second.handles.erase(handle_id) != 0 ? PS4_OK : kErrorHandleNotFound;
}

int32_t sceNpWebApiAbortHandle(int32_t lib_context_id, int32_t handle_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.libs.find(lib_context_id);
    if (it == s.libs.end()) return kErrorLibContextNotFound;
    return it->second.handles.count(handle_id) != 0 ? PS4_OK : kErrorHandleNotFound;
}

int32_t sceNpWebApiCreateExtdPushEventFilter(int32_t lib_context_id, int32_t handle_id,
                                             const char* /*np_service_name*/, uint32_t /*np_service_label*/,
                                             const void* filter_params, uint64_t filter_param_count) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.libs.find(lib_context_id);
    if (it == s.libs.end()) return kErrorLibContextNotFound;
    if (it->second.handles.count(handle_id) == 0) return kErrorHandleNotFound;
    if (filter_param_count != 0 && filter_params == nullptr) return kErrorInvalidArgument;
    const int32_t id = s.next_filter++;
    it->second.filters[id] = filter_param_count;
    return id;
}

int32_t sceNpWebApiDeleteExtdPushEventFilter(int32_t lib_context_id, int32_t filter_id) {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.libs.find(lib_context_id);
    if (it == s.libs.end()) return kErrorLibContextNotFound;
    return it->second.filters.erase(filter_id) != 0 ? PS4_OK : kErrorPushEventFilterNotFound;
}

std::size_t live_filters() {
    State& s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    std::size_t n = 0;
    for (const auto& [id, lib] : s.libs) n += lib.filters.size();
    return n;
}

int32_t sceNpWebApiCreateContextA(int32_t lib_context_id, int32_t user_id) {
    if (!lib_context_info(lib_context_id, nullptr)) return kErrorLibContextNotFound;
    if (user_id != libSceUserService::kUserId) return kErrorUserNotFound;
    return kErrorNotSignedIn;  // no PSN account
}

int32_t sceNpWebApiCreateContext(int32_t lib_context_id, const void* online_id) {
    if (!lib_context_info(lib_context_id, nullptr)) return kErrorLibContextNotFound;
    if (online_id == nullptr) return kErrorInvalidArgument;
    return kErrorNotSignedIn;
}

int32_t sceNpWebApiDeleteContext(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiCreateRequest(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiRegisterExtdPushEventCallbackA(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiUnregisterExtdPushEventCallback(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiRegisterPushEventCallback(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiUnregisterPushEventCallback(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiRegisterServicePushEventCallback(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiUnregisterServicePushEventCallback(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiRegisterNotificationCallback(int32_t id) { return no_such_user_context(id); }
int32_t sceNpWebApiUnregisterNotificationCallback(int32_t id) { return no_such_user_context(id); }

int32_t sceNpWebApiSendRequest(int64_t id) { return no_such_request(id); }
int32_t sceNpWebApiSendRequest2(int64_t id) { return no_such_request(id); }
int32_t sceNpWebApiReadData(int64_t id) { return no_such_request(id); }
int32_t sceNpWebApiAddHttpRequestHeader(int64_t id) { return no_such_request(id); }
int32_t sceNpWebApiGetHttpResponseHeaderValue(int64_t id) { return no_such_request(id); }
int32_t sceNpWebApiGetHttpResponseHeaderValueLength(int64_t id) { return no_such_request(id); }
int32_t sceNpWebApiGetHttpStatusCode(int64_t id) { return no_such_request(id); }
int32_t sceNpWebApiAbortRequest(int64_t id) { return no_such_request(id); }
int32_t sceNpWebApiDeleteRequest(int64_t id) { return no_such_request(id); }

}  // namespace ps4::libSceNpWebApi

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiInitialize(int32_t http_context_id, uint64_t pool_size) {
    return ps4::guest_call<&webapi::sceNpWebApiInitialize>("sceNpWebApiInitialize", http_context_id, pool_size);
}
PS4_REGISTER_NID("G3AnLNdRBjE", "sceNpWebApiInitialize", sceNpWebApiInitialize);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiTerminate(int32_t lib_context_id) {
    return ps4::guest_call<&webapi::sceNpWebApiTerminate>("sceNpWebApiTerminate", lib_context_id);
}
PS4_REGISTER_NID("asz3TtIqGF8", "sceNpWebApiTerminate", sceNpWebApiTerminate);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiGetMemoryPoolStats(int32_t lib_context_id, void* stats) {
    return ps4::guest_call<&webapi::sceNpWebApiGetMemoryPoolStats>("sceNpWebApiGetMemoryPoolStats", lib_context_id,
                                                                   stats);
}
PS4_REGISTER_NID("3OnubUs02UM", "sceNpWebApiGetMemoryPoolStats", sceNpWebApiGetMemoryPoolStats);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiCreateHandle(int32_t lib_context_id) {
    return ps4::guest_call<&webapi::sceNpWebApiCreateHandle>("sceNpWebApiCreateHandle", lib_context_id);
}
PS4_REGISTER_NID("79M-JqvvGo0", "sceNpWebApiCreateHandle", sceNpWebApiCreateHandle);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiDeleteHandle(int32_t lib_context_id, int32_t handle_id) {
    return ps4::guest_call<&webapi::sceNpWebApiDeleteHandle>("sceNpWebApiDeleteHandle", lib_context_id, handle_id);
}
PS4_REGISTER_NID("5Mn7TYwpl30", "sceNpWebApiDeleteHandle", sceNpWebApiDeleteHandle);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiAbortHandle(int32_t lib_context_id, int32_t handle_id) {
    return ps4::guest_call<&webapi::sceNpWebApiAbortHandle>("sceNpWebApiAbortHandle", lib_context_id, handle_id);
}
PS4_REGISTER_NID("WKcm4PeyJww", "sceNpWebApiAbortHandle", sceNpWebApiAbortHandle);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiCreateExtdPushEventFilter(int32_t lib_context_id, int32_t handle_id,
                                                                  const char* np_service_name,
                                                                  uint32_t np_service_label,
                                                                  const void* filter_params,
                                                                  uint64_t filter_param_count) {
    return ps4::guest_call<&webapi::sceNpWebApiCreateExtdPushEventFilter>(
        "sceNpWebApiCreateExtdPushEventFilter", lib_context_id, handle_id, np_service_name, np_service_label,
        filter_params, filter_param_count);
}
PS4_REGISTER_NID("M2BUB+DNEGE", "sceNpWebApiCreateExtdPushEventFilter", sceNpWebApiCreateExtdPushEventFilter);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiDeleteExtdPushEventFilter(int32_t lib_context_id, int32_t filter_id) {
    return ps4::guest_call<&webapi::sceNpWebApiDeleteExtdPushEventFilter>("sceNpWebApiDeleteExtdPushEventFilter",
                                                                          lib_context_id, filter_id);
}
PS4_REGISTER_NID("pfaJtb7SQ80", "sceNpWebApiDeleteExtdPushEventFilter", sceNpWebApiDeleteExtdPushEventFilter);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiCreateContextA(int32_t lib_context_id, int32_t user_id) {
    return ps4::guest_call<&webapi::sceNpWebApiCreateContextA>("sceNpWebApiCreateContextA", lib_context_id, user_id);
}
PS4_REGISTER_NID("zk6c65xoyO0", "sceNpWebApiCreateContextA", sceNpWebApiCreateContextA);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiCreateContext(int32_t lib_context_id, const void* online_id) {
    return ps4::guest_call<&webapi::sceNpWebApiCreateContext>("sceNpWebApiCreateContext", lib_context_id, online_id);
}
PS4_REGISTER_NID("x1Y7yiYSk7c", "sceNpWebApiCreateContext", sceNpWebApiCreateContext);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiDeleteContext(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiDeleteContext>("sceNpWebApiDeleteContext", id);
}
PS4_REGISTER_NID("XUjdsSTTZ3U", "sceNpWebApiDeleteContext", sceNpWebApiDeleteContext);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiCreateRequest(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiCreateRequest>("sceNpWebApiCreateRequest", id);
}
PS4_REGISTER_NID("rdgs5Z1MyFw", "sceNpWebApiCreateRequest", sceNpWebApiCreateRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiRegisterExtdPushEventCallbackA(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiRegisterExtdPushEventCallbackA>("sceNpWebApiRegisterExtdPushEventCallbackA", id);
}
PS4_REGISTER_NID("jhXKGQJ4egI", "sceNpWebApiRegisterExtdPushEventCallbackA", sceNpWebApiRegisterExtdPushEventCallbackA);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiUnregisterExtdPushEventCallback(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiUnregisterExtdPushEventCallback>("sceNpWebApiUnregisterExtdPushEventCallback", id);
}
PS4_REGISTER_NID("PqCY25FMzPs", "sceNpWebApiUnregisterExtdPushEventCallback", sceNpWebApiUnregisterExtdPushEventCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiRegisterPushEventCallback(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiRegisterPushEventCallback>("sceNpWebApiRegisterPushEventCallback", id);
}
PS4_REGISTER_NID("PfSTDCgNMgc", "sceNpWebApiRegisterPushEventCallback", sceNpWebApiRegisterPushEventCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiUnregisterPushEventCallback(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiUnregisterPushEventCallback>("sceNpWebApiUnregisterPushEventCallback", id);
}
PS4_REGISTER_NID("qK4o2656W4w", "sceNpWebApiUnregisterPushEventCallback", sceNpWebApiUnregisterPushEventCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiRegisterServicePushEventCallback(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiRegisterServicePushEventCallback>("sceNpWebApiRegisterServicePushEventCallback", id);
}
PS4_REGISTER_NID("kJQJE0uKm5w", "sceNpWebApiRegisterServicePushEventCallback", sceNpWebApiRegisterServicePushEventCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiUnregisterServicePushEventCallback(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiUnregisterServicePushEventCallback>("sceNpWebApiUnregisterServicePushEventCallback", id);
}
PS4_REGISTER_NID("2edrkr0c-wg", "sceNpWebApiUnregisterServicePushEventCallback", sceNpWebApiUnregisterServicePushEventCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiRegisterNotificationCallback(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiRegisterNotificationCallback>("sceNpWebApiRegisterNotificationCallback", id);
}
PS4_REGISTER_NID("HVgWmGIOKdk", "sceNpWebApiRegisterNotificationCallback", sceNpWebApiRegisterNotificationCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiUnregisterNotificationCallback(int32_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiUnregisterNotificationCallback>("sceNpWebApiUnregisterNotificationCallback", id);
}
PS4_REGISTER_NID("wjYEvo4xbcA", "sceNpWebApiUnregisterNotificationCallback", sceNpWebApiUnregisterNotificationCallback);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiSendRequest(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiSendRequest>("sceNpWebApiSendRequest", id);
}
PS4_REGISTER_NID("kVbL4hL3K7w", "sceNpWebApiSendRequest", sceNpWebApiSendRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiSendRequest2(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiSendRequest2>("sceNpWebApiSendRequest2", id);
}
PS4_REGISTER_NID("KjNeZ-29ysQ", "sceNpWebApiSendRequest2", sceNpWebApiSendRequest2);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiReadData(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiReadData>("sceNpWebApiReadData", id);
}
PS4_REGISTER_NID("CQtPRSF6Ds8", "sceNpWebApiReadData", sceNpWebApiReadData);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiAddHttpRequestHeader(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiAddHttpRequestHeader>("sceNpWebApiAddHttpRequestHeader", id);
}
PS4_REGISTER_NID("joRjtRXTFoc", "sceNpWebApiAddHttpRequestHeader", sceNpWebApiAddHttpRequestHeader);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiGetHttpResponseHeaderValue(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiGetHttpResponseHeaderValue>("sceNpWebApiGetHttpResponseHeaderValue", id);
}
PS4_REGISTER_NID("VwJ5L0Higg0", "sceNpWebApiGetHttpResponseHeaderValue", sceNpWebApiGetHttpResponseHeaderValue);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiGetHttpResponseHeaderValueLength(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiGetHttpResponseHeaderValueLength>("sceNpWebApiGetHttpResponseHeaderValueLength", id);
}
PS4_REGISTER_NID("743ZzEBzlV8", "sceNpWebApiGetHttpResponseHeaderValueLength", sceNpWebApiGetHttpResponseHeaderValueLength);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiGetHttpStatusCode(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiGetHttpStatusCode>("sceNpWebApiGetHttpStatusCode", id);
}
PS4_REGISTER_NID("k210oKgP80Y", "sceNpWebApiGetHttpStatusCode", sceNpWebApiGetHttpStatusCode);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiAbortRequest(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiAbortRequest>("sceNpWebApiAbortRequest", id);
}
PS4_REGISTER_NID("JzhYTP2fG18", "sceNpWebApiAbortRequest", sceNpWebApiAbortRequest);

PS4_API int32_t PS4_SYSV_ABI sceNpWebApiDeleteRequest(int64_t id) {
    return ps4::guest_call<&webapi::sceNpWebApiDeleteRequest>("sceNpWebApiDeleteRequest", id);
}
PS4_REGISTER_NID("noQgleu+KLE", "sceNpWebApiDeleteRequest", sceNpWebApiDeleteRequest);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceNpWebApi)
