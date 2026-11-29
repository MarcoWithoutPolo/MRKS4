#pragma once
// libSceNpWebApi — clean-room native replacement for the NP Web API (REST calls to PSN services
// and their push events).
//
// What is local works: library contexts (on top of a libSceHttp context, pool size recorded),
// handles for aborting blocking calls, and extended push-event filters (which push events the
// title wants). A user context needs the user signed in to PSN, and the local user has no PSN
// account (owner decision, docs/np_offline.md): SCE_NP_WEBAPI_ERROR_NOT_SIGNED_IN for the
// logged-in user, SCE_NP_ERROR_USER_NOT_FOUND for any other id. So no user context, request or
// push callback can exist: those calls answer USER_CONTEXT_NOT_FOUND / REQUEST_NOT_FOUND. Nothing
// is ever sent to a server.

#include <cstddef>
#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceNpWebApi {

inline constexpr int32_t kErrorUserNotFound = static_cast<int32_t>(0x80550007u);           // SCE_NP_ERROR_USER_NOT_FOUND
inline constexpr int32_t kErrorInvalidArgument = static_cast<int32_t>(0x80552902u);        // SCE_NP_WEBAPI_ERROR_INVALID_ARGUMENT
inline constexpr int32_t kErrorLibContextNotFound = static_cast<int32_t>(0x80552904u);     // SCE_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND
inline constexpr int32_t kErrorUserContextNotFound = static_cast<int32_t>(0x80552905u);    // SCE_NP_WEBAPI_ERROR_USER_CONTEXT_NOT_FOUND
inline constexpr int32_t kErrorRequestNotFound = static_cast<int32_t>(0x80552906u);        // SCE_NP_WEBAPI_ERROR_REQUEST_NOT_FOUND
inline constexpr int32_t kErrorNotSignedIn = static_cast<int32_t>(0x80552907u);            // SCE_NP_WEBAPI_ERROR_NOT_SIGNED_IN
inline constexpr int32_t kErrorPushEventFilterNotFound = static_cast<int32_t>(0x8055290Bu);  // SCE_NP_WEBAPI_ERROR_PUSH_EVENT_FILTER_NOT_FOUND
inline constexpr int32_t kErrorHandleNotFound = static_cast<int32_t>(0x8055290Du);         // SCE_NP_WEBAPI_ERROR_HANDLE_NOT_FOUND

// ---- Library contexts ----
/// A library context over the libSceHttp context `http_context_id` with a `pool_size` byte
/// memory pool (God of War: edi = the sceHttpInit result, rsi = pool size): its id (> 0).
PS4_API int32_t sceNpWebApiInitialize(int32_t http_context_id, uint64_t pool_size);
/// Ends a library context and the handles and filters made on it; kErrorLibContextNotFound
/// for an unknown id.
PS4_API int32_t sceNpWebApiTerminate(int32_t lib_context_id);
struct LibContextInfo {
    int32_t http_context_id;
    uint64_t pool_size;
};
/// What Initialize recorded for a live library context; false if there is none.
PS4_API bool lib_context_info(int32_t lib_context_id, LibContextInfo* out);
/// Pool statistics: kErrorLibContextNotFound / kErrorInvalidArgument; for a live context it
/// fails loudly (the statistics layout is not documented).
PS4_API int32_t sceNpWebApiGetMemoryPoolStats(int32_t lib_context_id, void* stats);

// ---- Handles (to abort blocking calls) ----
/// A handle on a library context (> 0), or kErrorLibContextNotFound.
PS4_API int32_t sceNpWebApiCreateHandle(int32_t lib_context_id);
/// kErrorLibContextNotFound / kErrorHandleNotFound, else 0.
PS4_API int32_t sceNpWebApiDeleteHandle(int32_t lib_context_id, int32_t handle_id);
/// Nothing ever blocks offline, so there is nothing to abort: the same checks, else 0.
PS4_API int32_t sceNpWebApiAbortHandle(int32_t lib_context_id, int32_t handle_id);

// ---- Extended push-event filters ----
/// A filter for push events of a PSN service (God of War: library context, a handle, service
/// name NULL, service label, a parameter array and its count). kErrorLibContextNotFound /
/// kErrorHandleNotFound, kErrorInvalidArgument for a count without an array; else its id (> 0).
/// The parameters are not interpreted: no push event is ever received.
PS4_API int32_t sceNpWebApiCreateExtdPushEventFilter(int32_t lib_context_id, int32_t handle_id,
                                                     const char* np_service_name, uint32_t np_service_label,
                                                     const void* filter_params, uint64_t filter_param_count);
/// kErrorLibContextNotFound / kErrorPushEventFilterNotFound, else 0.
PS4_API int32_t sceNpWebApiDeleteExtdPushEventFilter(int32_t lib_context_id, int32_t filter_id);
PS4_API std::size_t live_filters();

// ---- User contexts: the user has no PSN account ----
/// kErrorLibContextNotFound, then kErrorNotSignedIn for the logged-in user and
/// kErrorUserNotFound for any other id (God of War: edi = library context, esi = user id).
PS4_API int32_t sceNpWebApiCreateContextA(int32_t lib_context_id, int32_t user_id);
/// Older form naming the user by its online id: nobody is signed in, so kErrorNotSignedIn
/// (after the library-context and NULL checks).
PS4_API int32_t sceNpWebApiCreateContext(int32_t lib_context_id, const void* online_id);

/// These take a user context id first, and none exists: kErrorUserContextNotFound.
PS4_API int32_t sceNpWebApiDeleteContext(int32_t user_context_id);
PS4_API int32_t sceNpWebApiCreateRequest(int32_t user_context_id);
PS4_API int32_t sceNpWebApiRegisterExtdPushEventCallbackA(int32_t user_context_id);
PS4_API int32_t sceNpWebApiUnregisterExtdPushEventCallback(int32_t user_context_id);
PS4_API int32_t sceNpWebApiRegisterPushEventCallback(int32_t user_context_id);
PS4_API int32_t sceNpWebApiUnregisterPushEventCallback(int32_t user_context_id);
PS4_API int32_t sceNpWebApiRegisterServicePushEventCallback(int32_t user_context_id);
PS4_API int32_t sceNpWebApiUnregisterServicePushEventCallback(int32_t user_context_id);
PS4_API int32_t sceNpWebApiRegisterNotificationCallback(int32_t user_context_id);
PS4_API int32_t sceNpWebApiUnregisterNotificationCallback(int32_t user_context_id);

/// These take a request id first (64-bit; God of War passes it in rdi), and none exists:
/// kErrorRequestNotFound.
PS4_API int32_t sceNpWebApiSendRequest(int64_t request_id);
PS4_API int32_t sceNpWebApiSendRequest2(int64_t request_id);
PS4_API int32_t sceNpWebApiReadData(int64_t request_id);
PS4_API int32_t sceNpWebApiAddHttpRequestHeader(int64_t request_id);
PS4_API int32_t sceNpWebApiGetHttpResponseHeaderValue(int64_t request_id);
PS4_API int32_t sceNpWebApiGetHttpResponseHeaderValueLength(int64_t request_id);
PS4_API int32_t sceNpWebApiGetHttpStatusCode(int64_t request_id);
PS4_API int32_t sceNpWebApiAbortRequest(int64_t request_id);
PS4_API int32_t sceNpWebApiDeleteRequest(int64_t request_id);

}  // namespace ps4::libSceNpWebApi

PS4_DECLARE_NID_TABLE(libSceNpWebApi);
