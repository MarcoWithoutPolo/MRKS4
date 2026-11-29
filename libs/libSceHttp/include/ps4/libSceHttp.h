#pragma once
// libSceHttp — clean-room native replacement (HTTP client).
//
// Relinked titles are offline (the user's choice, matching libSceNetCtl's "disconnected"):
// contexts, templates, connections, requests and their settings are kept, nothing is sent
// to a host. Sending fails with the documented SCE_HTTP_ERROR code an offline console gives
// (psdevwiki table, see docs/np_offline.md); programming errors (unknown ids, NULL outputs)
// fail loudly.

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
/// Settings setters take a template, connection or request id (each keeps its own copy;
/// connections and requests start from their parent's). Throw for any other id.
/// Timeouts, in microseconds.
PS4_API int32_t sceHttpSetConnectTimeOut(int32_t id, uint32_t usec);
PS4_API int32_t sceHttpSetSendTimeOut(int32_t id, uint32_t usec);
PS4_API int32_t sceHttpSetRecvTimeOut(int32_t id, uint32_t usec);
/// Name resolution: timeout in microseconds and how many retries.
PS4_API int32_t sceHttpSetResolveTimeOut(int32_t id, uint32_t usec);
PS4_API int32_t sceHttpSetResolveRetry(int32_t id, int32_t retry);
/// Non-blocking mode (0 off, anything else on). A non-blocking request's send answers
/// kErrorEagain first (see sceHttpSendRequest).
PS4_API int32_t sceHttpSetNonblock(int32_t id, int32_t enable);
/// Adds a request header: name, value and mode are recorded as given (the meaning of the
/// mode values is not documented in our references; nothing is sent offline, so it is never
/// interpreted). Throws for an unknown id and for a NULL name or value.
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

// ---- Connections and requests ----------------------------------------------------------
//
// Error codes: the psdevwiki PS4 error table (via the CSV dump in
// github.com/BenjaminFaal/ps4-error-codes); see docs/np_offline.md, "Other codes".
inline constexpr int32_t kErrorUnknownScheme = static_cast<int32_t>(0x80431061u);  // invalid scheme
inline constexpr int32_t kErrorBeforeSend = static_cast<int32_t>(0x80431065u);     // request not sent yet
inline constexpr int32_t kErrorAfterSend = static_cast<int32_t>(0x80431066u);      // request API after send
inline constexpr int32_t kErrorUnknownMethod = static_cast<int32_t>(0x8043106Bu);  // invalid method
inline constexpr int32_t kErrorAborted = static_cast<int32_t>(0x80431080u);        // interruption API called
inline constexpr int32_t kErrorOutOfSize = static_cast<int32_t>(0x80431104u);      // buffer too small
inline constexpr int32_t kErrorInvalidUrl = static_cast<int32_t>(0x80433060u);     // invalid URL
/// SCE_HTTP_ERROR_RESOLVER_ENODNS, "DNS server not specified": what sending answers offline.
/// With no network connection the console has no DNS server, so name resolution - the first
/// step of every request - fails with it.
inline constexpr int32_t kErrorResolverNoDns = static_cast<int32_t>(0x80436002u);

/// SCE_HTTP_METHOD_*: GET, POST, HEAD, OPTIONS, PUT, DELETE, TRACE, CONNECT (0 - 7).
inline constexpr int32_t kMethodGet = 0, kMethodPost = 1, kMethodHead = 2, kMethodConnect = 7;

/// Creates a connection from a template to the host of an absolute http:// or https:// URL.
/// The connection copies the template's settings (timeouts, non-blocking mode, headers,
/// HTTPS options) and keeps its own from then on. Returns its id, kErrorInvalidUrl for a URL
/// without scheme or host (or a bad port) and kErrorUnknownScheme for another scheme. Throws
/// for an id that is not a template and for a NULL URL.
PS4_API int32_t sceHttpCreateConnectionWithURL(int32_t template_id, const char* url, bool keep_alive);
/// Deletes a connection. Its requests stay usable (they hold their own copy of the settings).
/// Throws for an id that is not a connection.
PS4_API int32_t sceHttpDeleteConnection(int32_t connection);
/// Creates a request on a connection for an absolute URL (method 0 - 7) and returns its id.
/// It copies the connection's settings. kErrorUnknownMethod for another method,
/// kErrorInvalidUrl / kErrorUnknownScheme as for connections. Throws for an id that is not
/// a connection and for a NULL URL.
PS4_API int32_t sceHttpCreateRequestWithURL(int32_t connection, int32_t method, const char* url,
                                            uint64_t content_length);
/// Deletes a request. Throws for an id that is not a request.
PS4_API int32_t sceHttpDeleteRequest(int32_t request);
/// Sets the request body's length. kErrorAfterSend once the request was sent. Throws for an
/// id that is not a request.
PS4_API int32_t sceHttpSetRequestContentLength(int32_t request, uint64_t content_length);
/// Sends a request. Offline it never reaches a host: it fails in this call with
/// kErrorResolverNoDns, blocking or not (Bloodborne's non-blocking sender treats any code
/// other than EAGAIN / BUSY / TIMEOUT as a failed request and does not wait for an event).
/// A second send returns kErrorAfterSend. Throws for an id that is not a request and for post data with a NULL pointer.
PS4_API int32_t sceHttpSendRequest(int32_t request, const void* post_data, size_t size);
/// Response queries. No response is ever received offline, so all three return
/// kErrorBeforeSend (before and after a failed send alike). Throw for an id that is not a
/// request and for NULL outputs.
PS4_API int32_t sceHttpGetStatusCode(int32_t request, int32_t* status_code);
PS4_API int32_t sceHttpGetResponseContentLength(int32_t request, int32_t* result, size_t* content_length);
PS4_API int32_t sceHttpReadData(int32_t request, void* data, uint32_t size);

/// HTTPS options of a template, connection or request: a bit mask; Enable sets bits,
/// Disable clears them. Connections and requests start with their parent's mask. Nothing
/// is verified offline, so the bits are only recorded. Throws for an unknown id.
PS4_API int32_t sceHttpsEnableOption(int32_t id, uint32_t flags);
PS4_API int32_t sceHttpsDisableOption(int32_t id, uint32_t flags);

// ---- Epoll waits -------------------------------------------------------------------------
//
// Argument shapes come from Bloodborne's call sites; nothing in our sources documents them.

/// SceHttpNBEvent. Its layout and event-flag values are not documented in our sources, so
/// it stays opaque: we never fill one. (Bloodborne's buffer has a 24-byte stride.)
struct NbEvent;

/// Attaches a request to an epoll handle of its context, with a value reported back in its
/// events. Throws for an id that is not a request and for a handle that is not a live epoll
/// handle of the request's context.
PS4_API int32_t sceHttpSetEpoll(int32_t request, EpollHandle handle, void* user_arg);
/// Detaches a request from its epoll handle (none attached: nothing to do). Throws for an id
/// that is not a request. Destroying an epoll handle detaches its requests too.
PS4_API int32_t sceHttpUnsetEpoll(int32_t request);
/// Waits up to `timeout_us` microseconds (the unit of this library's other timeouts;
/// Bloodborne polls with 0) for request events and returns how many were written.
/// Offline a send fails in its own call, so no request ever has an event: the wait returns
/// 0 when the timeout expires, or kErrorAborted when sceHttpAbortWaitRequest is called on
/// the handle meanwhile. Throws for a handle that is not live, for NULL events or fewer
/// than 1, for a negative timeout (meaning undocumented) and when the handle is destroyed
/// during the wait.
PS4_API int32_t sceHttpWaitRequest(EpollHandle handle, NbEvent* events, int32_t max_events, int32_t timeout_us);
/// Ends the waits in progress on a handle (they return kErrorAborted). Throws for a handle
/// that is not live.
PS4_API int32_t sceHttpAbortWaitRequest(EpollHandle handle);
/// The epoll handle a request is attached to (nullptr: none) and its value (tests).
PS4_API EpollHandle request_epoll(int32_t request, void** user_arg);

// ---- URIs --------------------------------------------------------------------------------

/// Percent-encodes `in` (RFC 3986): every byte except the unreserved characters
/// A-Z a-z 0-9 - . _ ~ becomes %XX with upper-case hex digits. *require receives the size
/// the result needs, its terminating NUL included. `out` NULL: only *require is written.
/// Otherwise `prepare` is the size of `out`; too small: kErrorOutOfSize and `out` is left
/// alone. Throws for a NULL input and for NULL `out` and `require` together.
PS4_API int32_t sceHttpUriEscape(char* out, size_t* require, size_t prepare, const char* in);

/// What a connection or request holds (tests, diagnostics). Throws for another id.
struct ObjectInfo {
    int32_t context;
    int32_t parent;  // template of a connection, connection of a request
    std::string scheme, host, path;
    uint16_t port;
    bool keep_alive;      // connections
    int32_t method;       // requests
    uint64_t content_length;
    TemplateInfo settings;  // inherited and own settings (settings.context = context)
    uint32_t https_flags;
    std::vector<RequestHeader> headers;
};
PS4_API ObjectInfo connection_info(int32_t connection);
PS4_API ObjectInfo request_info(int32_t request);
PS4_API uint32_t https_flags(int32_t id);

}  // namespace ps4::libSceHttp

PS4_DECLARE_NID_TABLE(libSceHttp);
