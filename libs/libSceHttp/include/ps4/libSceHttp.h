#pragma once
// libSceHttp — clean-room native replacement (HTTP client).
//
// Relinked titles are offline (the user's choice, matching libSceNetCtl's "disconnected"):
// contexts, templates and settings are kept, nothing is sent to a host. Error codes of this
// library are not in our references: misuse fails loudly.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceHttp {

/// Starts an HTTP context on a libSceNet pool and a libSceSsl context and returns its id
/// (1, 2, ...). Throws for a pool or SSL context that does not exist and for size 0.
PS4_API int32_t sceHttpInit(int32_t net_pool, int32_t ssl_context, uint64_t pool_size);
/// Ends a context and its templates. Throws for an unknown id.
PS4_API int32_t sceHttpTerm(int32_t context);

inline constexpr int32_t kVersion1_0 = 1, kVersion1_1 = 2;  // SCE_HTTP_VERSION_*

/// SceSslData: one certificate in memory.
struct SslData {
    const void* data;
    size_t size;
};

/// Creates a request template (user agent, HTTP version, auto proxy) and returns its id.
/// Throws for an unknown context or version.
PS4_API int32_t sceHttpCreateTemplate(int32_t context, const char* user_agent, int32_t version, int32_t auto_proxy);
PS4_API int32_t sceHttpDeleteTemplate(int32_t id);
/// Timeouts of a template, in microseconds. Throws for an id that is not a template.
PS4_API int32_t sceHttpSetConnectTimeOut(int32_t id, uint32_t usec);
PS4_API int32_t sceHttpSetSendTimeOut(int32_t id, uint32_t usec);
PS4_API int32_t sceHttpSetRecvTimeOut(int32_t id, uint32_t usec);
/// Name resolution of a template: timeout in microseconds and how many retries.
PS4_API int32_t sceHttpSetResolveTimeOut(int32_t id, uint32_t usec);
PS4_API int32_t sceHttpSetResolveRetry(int32_t id, int32_t retry);
/// Non-blocking mode of a template (0 off, anything else on): recorded. Connections and
/// requests made from it inherit it once they are modelled.
PS4_API int32_t sceHttpSetNonblock(int32_t id, int32_t enable);
/// Adds a request header to a template: name, value and mode are recorded as given (the
/// meaning of the mode values is not documented in our references; nothing is sent offline,
/// so it is only interpreted once requests are modelled). Throws for an id that is not a
/// template and for a NULL name or value.
PS4_API int32_t sceHttpAddRequestHeader(int32_t id, const char* name, const char* value, uint32_t mode);
struct RequestHeader {
    std::string name;
    std::string value;
    uint32_t mode;
};
PS4_API std::vector<RequestHeader> request_headers(int32_t id);

/// SceHttpEpollHandle: an opaque handle titles wait on for non-blocking requests.
using EpollHandle = void*;
/// Creates an epoll handle on a context and writes it to *handle. Throws for an unknown
/// context or a NULL output.
PS4_API int32_t sceHttpCreateEpoll(int32_t context, EpollHandle* handle);
/// Destroys an epoll handle of `context`. Throws for an unknown handle or one of another
/// context. sceHttpTerm destroys a context's remaining handles.
PS4_API int32_t sceHttpDestroyEpoll(int32_t context, EpollHandle handle);
/// The live epoll handles of a context (tests, diagnostics).
PS4_API std::size_t epoll_handles(int32_t context);
/// Adds `ca_count` CA certificates to a context. Client certificates throw (not modelled).
PS4_API int32_t sceHttpsLoadCert(int32_t context, int32_t ca_count, const SslData* const* ca_list,
                                 const SslData* cert, const SslData* private_key);

/// What a template holds and how many CA certificates a context has (tests, diagnostics).
struct TemplateInfo {
    int32_t context;
    std::string user_agent;
    int32_t version;
    bool auto_proxy;
    uint32_t connect_timeout_us, send_timeout_us, recv_timeout_us;
    uint32_t resolve_timeout_us;
    int32_t resolve_retry;
    bool nonblocking;
};
PS4_API TemplateInfo template_info(int32_t id);
PS4_API int32_t ca_certificates(int32_t context);

}  // namespace ps4::libSceHttp

PS4_DECLARE_NID_TABLE(libSceHttp);
