// libSceHttp: hand-written functions. Generated stubs live in libSceHttp_stubs.gen.cpp.
//
// Relinked titles are offline (the user's choice; libSceNetCtl reports "disconnected"):
// contexts, templates, connections, requests and their settings are kept, but nothing is
// ever sent to a host: sending fails the way it does on a console without a network.

#include "ps4/libSceHttp.h"

#include <cctype>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/libSceNet.h"
#include "ps4/libSceSsl.h"

namespace {

namespace http = ps4::libSceHttp;

struct Context {
    int32_t ca_certificates = 0;
};

struct Template {
    int32_t context = 0;
    std::string user_agent;
    int32_t version = 0;
    bool auto_proxy = false;
    uint32_t connect_timeout_us = 0, send_timeout_us = 0, recv_timeout_us = 0;
    uint32_t resolve_timeout_us = 0;
    int32_t resolve_retry = 0;
    bool nonblocking = false;
    uint32_t https_flags = 0;
    std::vector<ps4::libSceHttp::RequestHeader> headers;
};

// An absolute URL split into what a connection needs.
struct Url {
    std::string scheme, host, path;
    uint16_t port = 0;
};

// Connections and requests copy their parent's settings when created and keep their own.
struct Connection {
    Template settings;
    int32_t template_id = 0;
    Url url;
    bool keep_alive = false;
};


struct Request {
    Template settings;
    int32_t connection = 0;
    int32_t method = 0;
    Url url;
    uint64_t content_length = 0;
    bool sent = false;
    void* epoll = nullptr;  // set by sceHttpSetEpoll
    void* epoll_user_arg = nullptr;
};

struct Epoll {
    int32_t context = 0;
    uint64_t aborts = 0;  // sceHttpAbortWaitRequest calls: a wait that sees it change ends
};

std::mutex g_lock;
std::condition_variable g_epoll_changed;  // abort or destroy of an epoll handle
std::map<int32_t, Context> g_contexts;
std::map<Epoll*, std::unique_ptr<Epoll>> g_epolls;
std::map<int32_t, Template> g_templates;
std::map<int32_t, Connection> g_connections;
std::map<int32_t, Request> g_requests;
int32_t g_next_id = 1;  // one id space for contexts, templates, connections and requests

Template& template_of(const char* fn, int32_t id) {
    const auto it = g_templates.find(id);
    if (it == g_templates.end()) {
        throw std::invalid_argument(std::string(fn) + ": " + std::to_string(id) + " is not a template");
    }
    return it->second;
}

// The settings of a template, connection or request (the setters take any of the three).
Template& settings_of(const char* fn, int32_t id) {
    if (const auto t = g_templates.find(id); t != g_templates.end()) return t->second;
    if (const auto c = g_connections.find(id); c != g_connections.end()) return c->second.settings;
    if (const auto r = g_requests.find(id); r != g_requests.end()) return r->second.settings;
    throw std::invalid_argument(std::string(fn) + ": " + std::to_string(id) +
                                " is not a template, connection or request");
}

Connection& connection_of(const char* fn, int32_t id) {
    const auto it = g_connections.find(id);
    if (it == g_connections.end()) {
        throw std::invalid_argument(std::string(fn) + ": " + std::to_string(id) + " is not a connection");
    }
    return it->second;
}

Request& request_of(const char* fn, int32_t id) {
    const auto it = g_requests.find(id);
    if (it == g_requests.end()) {
        throw std::invalid_argument(std::string(fn) + ": " + std::to_string(id) + " is not a request");
    }
    return it->second;
}

// Splits "scheme://[user@]host[:port][/path]" (host may be a bracketed IPv6 address).
// Returns 0, kErrorInvalidUrl or kErrorUnknownScheme.
int32_t parse_url(const char* text, Url& out) {
    const std::string url(text);
    const auto sep = url.find("://");
    if (sep == std::string::npos || sep == 0) return http::kErrorInvalidUrl;
    std::string scheme = url.substr(0, sep);
    for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (scheme != "http" && scheme != "https") return http::kErrorUnknownScheme;
    const auto auth_begin = sep + 3;
    const auto auth_end = url.find_first_of("/?#", auth_begin);
    std::string authority = url.substr(auth_begin, auth_end == std::string::npos ? std::string::npos
                                                                                   : auth_end - auth_begin);
    if (const auto at = authority.rfind('@'); at != std::string::npos) authority.erase(0, at + 1);
    std::string host, port;
    if (!authority.empty() && authority[0] == '[') {
        const auto close = authority.find(']');
        if (close == std::string::npos) return http::kErrorInvalidUrl;
        host = authority.substr(0, close + 1);
        const std::string rest = authority.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != ':') return http::kErrorInvalidUrl;
            port = rest.substr(1);
        }
    } else {
        const auto colon = authority.find(':');
        host = authority.substr(0, colon);
        if (colon != std::string::npos) port = authority.substr(colon + 1);
    }
    if (host.empty() || host == "[]") return http::kErrorInvalidUrl;
    uint32_t number = scheme == "https" ? 443 : 80;
    if (!port.empty()) {
        if (port.size() > 5) return http::kErrorInvalidUrl;
        number = 0;
        for (const char c : port) {
            if (c < '0' || c > '9') return http::kErrorInvalidUrl;
            number = number * 10 + static_cast<uint32_t>(c - '0');
        }
        if (number == 0 || number > 65535) return http::kErrorInvalidUrl;
    }
    out.scheme = scheme;
    out.host = host;
    out.port = static_cast<uint16_t>(number);
    out.path = auth_end == std::string::npos ? "/" : url.substr(auth_end);
    if (out.path.empty() || out.path[0] != '/') out.path.insert(0, "/");
    return 0;
}

http::TemplateInfo info_of(const Template& t) {
    return http::TemplateInfo{t.context, t.user_agent, t.version, t.auto_proxy, t.connect_timeout_us,
                              t.send_timeout_us, t.recv_timeout_us, t.resolve_timeout_us, t.resolve_retry,
                              t.nonblocking};
}

}  // namespace

// ---- Native implementations -------------------------------------------------
namespace ps4::libSceHttp {

int32_t sceHttpInit(int32_t net_pool, int32_t ssl_context, uint64_t pool_size) {
    if (!libSceNet::pool_exists(net_pool)) {
        throw std::invalid_argument("sceHttpInit: network pool " + std::to_string(net_pool) + " does not exist");
    }
    if (!libSceSsl::is_context(ssl_context)) {
        throw std::invalid_argument("sceHttpInit: SSL context " + std::to_string(ssl_context) + " does not exist");
    }
    if (pool_size == 0) throw std::invalid_argument("sceHttpInit: pool size 0");
    const std::lock_guard<std::mutex> guard(g_lock);
    const int32_t id = g_next_id++;
    g_contexts.emplace(id, Context{});
    return id;
}

int32_t sceHttpTerm(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_contexts.erase(context) == 0) {
        throw std::invalid_argument("sceHttpTerm: context " + std::to_string(context) + " does not exist");
    }
    for (auto it = g_templates.begin(); it != g_templates.end();) {
        it = it->second.context == context ? g_templates.erase(it) : std::next(it);
    }
    for (auto it = g_connections.begin(); it != g_connections.end();) {
        it = it->second.settings.context == context ? g_connections.erase(it) : std::next(it);
    }
    for (auto it = g_requests.begin(); it != g_requests.end();) {
        it = it->second.settings.context == context ? g_requests.erase(it) : std::next(it);
    }
    for (auto it = g_epolls.begin(); it != g_epolls.end();) {
        it = it->second->context == context ? g_epolls.erase(it) : std::next(it);
    }
    g_epoll_changed.notify_all();
    return PS4_OK;
}

int32_t sceHttpCreateEpoll(int32_t context, EpollHandle* handle) {
    if (handle == nullptr) throw std::invalid_argument("sceHttpCreateEpoll: null handle output");
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_contexts.count(context) == 0) {
        throw std::invalid_argument("sceHttpCreateEpoll: context " + std::to_string(context) + " does not exist");
    }
    auto e = std::make_unique<Epoll>();
    e->context = context;
    Epoll* raw = e.get();
    g_epolls.emplace(raw, std::move(e));
    *handle = raw;
    return PS4_OK;
}

int32_t sceHttpDestroyEpoll(int32_t context, EpollHandle handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_epolls.find(static_cast<Epoll*>(handle));
    if (it == g_epolls.end() || it->second->context != context) {
        throw std::invalid_argument("sceHttpDestroyEpoll: not an epoll handle of context " + std::to_string(context));
    }
    for (auto& [id, r] : g_requests) {
        if (r.epoll == handle) r.epoll = r.epoll_user_arg = nullptr;
    }
    g_epolls.erase(it);
    g_epoll_changed.notify_all();
    return PS4_OK;
}

std::size_t epoll_handles(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    std::size_t n = 0;
    for (const auto& [p, e] : g_epolls) n += e->context == context ? 1 : 0;
    return n;
}

int32_t sceHttpCreateTemplate(int32_t context, const char* user_agent, int32_t version, int32_t auto_proxy) {
    if (version != kVersion1_0 && version != kVersion1_1) {
        throw std::invalid_argument("sceHttpCreateTemplate: HTTP version " + std::to_string(version));
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    if (g_contexts.count(context) == 0) {
        throw std::invalid_argument("sceHttpCreateTemplate: context " + std::to_string(context) + " does not exist");
    }
    Template t;
    t.context = context;
    t.user_agent = user_agent != nullptr ? user_agent : "";
    t.version = version;
    t.auto_proxy = auto_proxy != 0;
    const int32_t id = g_next_id++;
    g_templates.emplace(id, std::move(t));
    return id;
}

int32_t sceHttpDeleteTemplate(int32_t id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    template_of("sceHttpDeleteTemplate", id);
    g_templates.erase(id);
    return PS4_OK;
}

int32_t sceHttpSetConnectTimeOut(int32_t id, uint32_t usec) {
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpSetConnectTimeOut", id).connect_timeout_us = usec;
    return PS4_OK;
}

int32_t sceHttpSetSendTimeOut(int32_t id, uint32_t usec) {
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpSetSendTimeOut", id).send_timeout_us = usec;
    return PS4_OK;
}

int32_t sceHttpSetRecvTimeOut(int32_t id, uint32_t usec) {
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpSetRecvTimeOut", id).recv_timeout_us = usec;
    return PS4_OK;
}

int32_t sceHttpSetResolveTimeOut(int32_t id, uint32_t usec) {
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpSetResolveTimeOut", id).resolve_timeout_us = usec;
    return PS4_OK;
}

int32_t sceHttpSetResolveRetry(int32_t id, int32_t retry) {
    if (retry < 0) throw std::invalid_argument("sceHttpSetResolveRetry: negative retry count");
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpSetResolveRetry", id).resolve_retry = retry;
    return PS4_OK;
}

int32_t sceHttpAddRequestHeader(int32_t id, const char* name, const char* value, uint32_t mode) {
    if (name == nullptr || value == nullptr) throw std::invalid_argument("sceHttpAddRequestHeader: null name or value");
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpAddRequestHeader", id).headers.push_back({name, value, mode});
    return PS4_OK;
}

std::vector<RequestHeader> request_headers(int32_t id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return settings_of("request_headers", id).headers;
}

int32_t sceHttpSetNonblock(int32_t id, int32_t enable) {
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpSetNonblock", id).nonblocking = enable != 0;
    return PS4_OK;
}

int32_t sceHttpsLoadCert(int32_t context, int32_t ca_count, const SslData* const* ca_list, const SslData* cert,
                         const SslData* private_key) {
    if (cert != nullptr || private_key != nullptr) {
        throw std::runtime_error("sceHttpsLoadCert: client certificates are not modelled yet");
    }
    if (ca_count < 0 || (ca_count > 0 && ca_list == nullptr)) {
        throw std::invalid_argument("sceHttpsLoadCert: " + std::to_string(ca_count) + " CA certificates, list " +
                                    (ca_list == nullptr ? "NULL" : "given"));
    }
    for (int32_t i = 0; i < ca_count; ++i) {
        if (ca_list[i] == nullptr || ca_list[i]->data == nullptr || ca_list[i]->size == 0) {
            throw std::invalid_argument("sceHttpsLoadCert: CA certificate " + std::to_string(i) + " is empty");
        }
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_contexts.find(context);
    if (it == g_contexts.end()) {
        throw std::invalid_argument("sceHttpsLoadCert: context " + std::to_string(context) + " does not exist");
    }
    it->second.ca_certificates += ca_count;  // kept for TLS; nothing connects while offline
    return PS4_OK;
}

TemplateInfo template_info(int32_t id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return info_of(template_of("template_info", id));
}

int32_t ca_certificates(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_contexts.find(context);
    return it == g_contexts.end() ? -1 : it->second.ca_certificates;
}

int32_t sceHttpCreateConnectionWithURL(int32_t template_id, const char* url, bool keep_alive) {
    if (url == nullptr) throw std::invalid_argument("sceHttpCreateConnectionWithURL: null URL");
    const std::lock_guard<std::mutex> guard(g_lock);
    Connection c;
    c.settings = template_of("sceHttpCreateConnectionWithURL", template_id);
    if (const int32_t err = parse_url(url, c.url); err != 0) return err;
    c.template_id = template_id;
    c.keep_alive = keep_alive;
    const int32_t id = g_next_id++;
    g_connections.emplace(id, std::move(c));
    return id;
}

int32_t sceHttpDeleteConnection(int32_t connection) {
    const std::lock_guard<std::mutex> guard(g_lock);
    connection_of("sceHttpDeleteConnection", connection);
    g_connections.erase(connection);
    return PS4_OK;
}

int32_t sceHttpCreateRequestWithURL(int32_t connection, int32_t method, const char* url, uint64_t content_length) {
    if (url == nullptr) throw std::invalid_argument("sceHttpCreateRequestWithURL: null URL");
    const std::lock_guard<std::mutex> guard(g_lock);
    const Connection& c = connection_of("sceHttpCreateRequestWithURL", connection);
    if (method < kMethodGet || method > kMethodConnect) return kErrorUnknownMethod;
    Request r;
    r.settings = c.settings;
    if (const int32_t err = parse_url(url, r.url); err != 0) return err;
    r.connection = connection;
    r.method = method;
    r.content_length = content_length;
    const int32_t id = g_next_id++;
    g_requests.emplace(id, std::move(r));
    return id;
}

int32_t sceHttpDeleteRequest(int32_t request) {
    const std::lock_guard<std::mutex> guard(g_lock);
    request_of("sceHttpDeleteRequest", request);
    g_requests.erase(request);
    return PS4_OK;
}

int32_t sceHttpSetRequestContentLength(int32_t request, uint64_t content_length) {
    const std::lock_guard<std::mutex> guard(g_lock);
    Request& r = request_of("sceHttpSetRequestContentLength", request);
    if (r.sent) return kErrorAfterSend;
    r.content_length = content_length;
    return PS4_OK;
}

int32_t sceHttpSendRequest(int32_t request, const void* post_data, size_t size) {
    if (post_data == nullptr && size != 0) {
        throw std::invalid_argument("sceHttpSendRequest: " + std::to_string(size) + " bytes of post data at NULL");
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    Request& r = request_of("sceHttpSendRequest", request);
    if (r.sent) return kErrorAfterSend;
    // Offline: resolving the host fails at once, there is no DNS server. Non-blocking
    // requests fail the same way, in this call, so nothing is left for an epoll wait to
    // report (Bloodborne waits on its epoll handle only after EAGAIN or BUSY).
    r.sent = true;
    return kErrorResolverNoDns;
}

int32_t sceHttpSetEpoll(int32_t request, EpollHandle handle, void* user_arg) {
    const std::lock_guard<std::mutex> guard(g_lock);
    Request& r = request_of("sceHttpSetEpoll", request);
    const auto it = g_epolls.find(static_cast<Epoll*>(handle));
    if (it == g_epolls.end() || it->second->context != r.settings.context) {
        throw std::invalid_argument("sceHttpSetEpoll: not an epoll handle of request " + std::to_string(request) +
                                    "'s context");
    }
    r.epoll = handle;
    r.epoll_user_arg = user_arg;
    return PS4_OK;
}

int32_t sceHttpUnsetEpoll(int32_t request) {
    const std::lock_guard<std::mutex> guard(g_lock);
    Request& r = request_of("sceHttpUnsetEpoll", request);
    r.epoll = r.epoll_user_arg = nullptr;
    return PS4_OK;
}

int32_t sceHttpWaitRequest(EpollHandle handle, NbEvent* events, int32_t max_events, int32_t timeout_us) {
    if (events == nullptr || max_events < 1) {
        throw std::invalid_argument("sceHttpWaitRequest: " + std::to_string(max_events) + " events at " +
                                    (events == nullptr ? "NULL" : "a buffer"));
    }
    if (timeout_us < 0) {
        throw std::runtime_error("sceHttpWaitRequest: negative timeout " + std::to_string(timeout_us) +
                                 " (its meaning is not documented)");
    }
    std::unique_lock<std::mutex> guard(g_lock);
    auto* e = static_cast<Epoll*>(handle);
    const auto it = g_epolls.find(e);
    if (it == g_epolls.end()) throw std::invalid_argument("sceHttpWaitRequest: not an epoll handle");
    // Offline, a send fails in its own call, so no request ever has an event to report:
    // the wait only ends by its timeout (0 events) or by sceHttpAbortWaitRequest.
    const uint64_t aborts = e->aborts;
    bool destroyed = false;
    const bool woken = g_epoll_changed.wait_for(guard, std::chrono::microseconds(timeout_us), [&] {
        destroyed = g_epolls.count(e) == 0;
        return destroyed || e->aborts != aborts;
    });
    if (destroyed) throw std::runtime_error("sceHttpWaitRequest: epoll handle destroyed while waited on");
    return woken ? kErrorAborted : 0;
}

int32_t sceHttpAbortWaitRequest(EpollHandle handle) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_epolls.find(static_cast<Epoll*>(handle));
    if (it == g_epolls.end()) throw std::invalid_argument("sceHttpAbortWaitRequest: not an epoll handle");
    ++it->second->aborts;
    g_epoll_changed.notify_all();
    return PS4_OK;
}

int32_t sceHttpUriEscape(char* out, size_t* require, size_t prepare, const char* in) {
    if (in == nullptr) throw std::invalid_argument("sceHttpUriEscape: null input");
    if (out == nullptr && require == nullptr) throw std::invalid_argument("sceHttpUriEscape: no output");
    const auto unreserved = [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
               c == '_' || c == '~';
    };
    size_t need = 1;  // the terminating NUL
    for (const char* p = in; *p != '\0'; ++p) need += unreserved(static_cast<unsigned char>(*p)) ? 1 : 3;
    if (require != nullptr) *require = need;
    if (out == nullptr) return PS4_OK;
    if (prepare < need) return kErrorOutOfSize;
    static constexpr char kHex[] = "0123456789ABCDEF";
    char* o = out;
    for (const char* p = in; *p != '\0'; ++p) {
        const auto c = static_cast<unsigned char>(*p);
        if (unreserved(c)) {
            *o++ = static_cast<char>(c);
        } else {
            *o++ = '%';
            *o++ = kHex[c >> 4];
            *o++ = kHex[c & 0xF];
        }
    }
    *o = '\0';
    return PS4_OK;
}

EpollHandle request_epoll(int32_t request, void** user_arg) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const Request& r = request_of("request_epoll", request);
    if (user_arg != nullptr) *user_arg = r.epoll_user_arg;
    return r.epoll;
}

int32_t sceHttpGetStatusCode(int32_t request, int32_t* status_code) {
    if (status_code == nullptr) throw std::invalid_argument("sceHttpGetStatusCode: null output");
    const std::lock_guard<std::mutex> guard(g_lock);
    request_of("sceHttpGetStatusCode", request);
    return kErrorBeforeSend;  // no response is ever received offline
}

int32_t sceHttpGetResponseContentLength(int32_t request, int32_t* result, size_t* content_length) {
    if (result == nullptr || content_length == nullptr) {
        throw std::invalid_argument("sceHttpGetResponseContentLength: null output");
    }
    const std::lock_guard<std::mutex> guard(g_lock);
    request_of("sceHttpGetResponseContentLength", request);
    return kErrorBeforeSend;
}

int32_t sceHttpReadData(int32_t request, void* data, uint32_t size) {
    if (data == nullptr && size != 0) throw std::invalid_argument("sceHttpReadData: null buffer");
    const std::lock_guard<std::mutex> guard(g_lock);
    request_of("sceHttpReadData", request);
    return kErrorBeforeSend;
}

int32_t sceHttpsEnableOption(int32_t id, uint32_t flags) {
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpsEnableOption", id).https_flags |= flags;
    return PS4_OK;
}

int32_t sceHttpsDisableOption(int32_t id, uint32_t flags) {
    const std::lock_guard<std::mutex> guard(g_lock);
    settings_of("sceHttpsDisableOption", id).https_flags &= ~flags;
    return PS4_OK;
}

uint32_t https_flags(int32_t id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return settings_of("https_flags", id).https_flags;
}

ObjectInfo connection_info(int32_t connection) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const Connection& c = connection_of("connection_info", connection);
    return ObjectInfo{c.settings.context, c.template_id, c.url.scheme, c.url.host, c.url.path, c.url.port,
                      c.keep_alive, 0, 0, info_of(c.settings), c.settings.https_flags, c.settings.headers};
}

ObjectInfo request_info(int32_t request) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const Request& r = request_of("request_info", request);
    return ObjectInfo{r.settings.context, r.connection, r.url.scheme, r.url.host, r.url.path, r.url.port, false,
                      r.method, r.content_length, info_of(r.settings), r.settings.https_flags, r.settings.headers};
}

}  // namespace ps4::libSceHttp

// ---- Guest entry points -------------------------------------------------------
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceHttpInit(int32_t net_pool, int32_t ssl_context, uint64_t pool_size) {
    return ps4::guest_call<&http::sceHttpInit>("sceHttpInit", net_pool, ssl_context, pool_size);
}
PS4_REGISTER_NID("A9cVMUtEp4Y", "sceHttpInit", sceHttpInit);

PS4_API int32_t PS4_SYSV_ABI sceHttpTerm(int32_t context) {
    return ps4::guest_call<&http::sceHttpTerm>("sceHttpTerm", context);
}
PS4_REGISTER_NID("Ik-KpLTlf7Q", "sceHttpTerm", sceHttpTerm);

PS4_API int32_t PS4_SYSV_ABI sceHttpCreateTemplate(int32_t context, const char* user_agent, int32_t version,
                                                   int32_t auto_proxy) {
    return ps4::guest_call<&http::sceHttpCreateTemplate>("sceHttpCreateTemplate", context, user_agent, version,
                                                         auto_proxy);
}
PS4_REGISTER_NID("0gYjPTR-6cY", "sceHttpCreateTemplate", sceHttpCreateTemplate);

PS4_API int32_t PS4_SYSV_ABI sceHttpDeleteTemplate(int32_t id) {
    return ps4::guest_call<&http::sceHttpDeleteTemplate>("sceHttpDeleteTemplate", id);
}
PS4_REGISTER_NID("4I8vEpuEhZ8", "sceHttpDeleteTemplate", sceHttpDeleteTemplate);

PS4_API int32_t PS4_SYSV_ABI sceHttpSetResolveTimeOut(int32_t id, uint32_t usec) {
    return ps4::guest_call<&http::sceHttpSetResolveTimeOut>("sceHttpSetResolveTimeOut", id, usec);
}
PS4_REGISTER_NID("Tc-hAYDKtQc", "sceHttpSetResolveTimeOut", sceHttpSetResolveTimeOut);

PS4_API int32_t PS4_SYSV_ABI sceHttpSetResolveRetry(int32_t id, int32_t retry) {
    return ps4::guest_call<&http::sceHttpSetResolveRetry>("sceHttpSetResolveRetry", id, retry);
}
PS4_REGISTER_NID("K1d1LqZRQHQ", "sceHttpSetResolveRetry", sceHttpSetResolveRetry);

PS4_API int32_t PS4_SYSV_ABI sceHttpAddRequestHeader(int32_t id, const char* name, const char* value, uint32_t mode) {
    return ps4::guest_call<&http::sceHttpAddRequestHeader>("sceHttpAddRequestHeader", id, name, value, mode);
}
PS4_REGISTER_NID("EY28T2bkN7k", "sceHttpAddRequestHeader", sceHttpAddRequestHeader);

PS4_API int32_t PS4_SYSV_ABI sceHttpCreateEpoll(int32_t context, http::EpollHandle* handle) {
    return ps4::guest_call<&http::sceHttpCreateEpoll>("sceHttpCreateEpoll", context, handle);
}
PS4_REGISTER_NID("6381dWF+xsQ", "sceHttpCreateEpoll", sceHttpCreateEpoll);

PS4_API int32_t PS4_SYSV_ABI sceHttpDestroyEpoll(int32_t context, http::EpollHandle handle) {
    return ps4::guest_call<&http::sceHttpDestroyEpoll>("sceHttpDestroyEpoll", context, handle);
}
PS4_REGISTER_NID("wYhXVfS2Et4", "sceHttpDestroyEpoll", sceHttpDestroyEpoll);

PS4_API int32_t PS4_SYSV_ABI sceHttpSetNonblock(int32_t id, int32_t enable) {
    return ps4::guest_call<&http::sceHttpSetNonblock>("sceHttpSetNonblock", id, enable);
}
PS4_REGISTER_NID("s2-NPIvz+iA", "sceHttpSetNonblock", sceHttpSetNonblock);

PS4_API int32_t PS4_SYSV_ABI sceHttpSetConnectTimeOut(int32_t id, uint32_t usec) {
    return ps4::guest_call<&http::sceHttpSetConnectTimeOut>("sceHttpSetConnectTimeOut", id, usec);
}
PS4_REGISTER_NID("0S9tTH0uqTU", "sceHttpSetConnectTimeOut", sceHttpSetConnectTimeOut);

PS4_API int32_t PS4_SYSV_ABI sceHttpSetSendTimeOut(int32_t id, uint32_t usec) {
    return ps4::guest_call<&http::sceHttpSetSendTimeOut>("sceHttpSetSendTimeOut", id, usec);
}
PS4_REGISTER_NID("xegFfZKBVlw", "sceHttpSetSendTimeOut", sceHttpSetSendTimeOut);

PS4_API int32_t PS4_SYSV_ABI sceHttpSetRecvTimeOut(int32_t id, uint32_t usec) {
    return ps4::guest_call<&http::sceHttpSetRecvTimeOut>("sceHttpSetRecvTimeOut", id, usec);
}
PS4_REGISTER_NID("yigr4V0-HTM", "sceHttpSetRecvTimeOut", sceHttpSetRecvTimeOut);

PS4_API int32_t PS4_SYSV_ABI sceHttpsLoadCert(int32_t context, int32_t ca_count,
                                              const http::SslData* const* ca_list, const http::SslData* cert,
                                              const http::SslData* private_key) {
    return ps4::guest_call<&http::sceHttpsLoadCert>("sceHttpsLoadCert", context, ca_count, ca_list, cert,
                                                    private_key);
}
PS4_REGISTER_NID("DK+GoXCNT04", "sceHttpsLoadCert", sceHttpsLoadCert);

PS4_API int32_t PS4_SYSV_ABI sceHttpCreateConnectionWithURL(int32_t template_id, const char* url, bool keep_alive) {
    return ps4::guest_call<&http::sceHttpCreateConnectionWithURL>("sceHttpCreateConnectionWithURL", template_id, url, keep_alive);
}
PS4_REGISTER_NID("qgxDBjorUxs", "sceHttpCreateConnectionWithURL", sceHttpCreateConnectionWithURL);

PS4_API int32_t PS4_SYSV_ABI sceHttpDeleteConnection(int32_t connection) {
    return ps4::guest_call<&http::sceHttpDeleteConnection>("sceHttpDeleteConnection", connection);
}
PS4_REGISTER_NID("P6A3ytpsiYc", "sceHttpDeleteConnection", sceHttpDeleteConnection);

PS4_API int32_t PS4_SYSV_ABI sceHttpCreateRequestWithURL(int32_t connection, int32_t method, const char* url, uint64_t content_length) {
    return ps4::guest_call<&http::sceHttpCreateRequestWithURL>("sceHttpCreateRequestWithURL", connection, method, url, content_length);
}
PS4_REGISTER_NID("Aeu5wVKkF9w", "sceHttpCreateRequestWithURL", sceHttpCreateRequestWithURL);

PS4_API int32_t PS4_SYSV_ABI sceHttpDeleteRequest(int32_t request) {
    return ps4::guest_call<&http::sceHttpDeleteRequest>("sceHttpDeleteRequest", request);
}
PS4_REGISTER_NID("qe7oZ+v4PWA", "sceHttpDeleteRequest", sceHttpDeleteRequest);

PS4_API int32_t PS4_SYSV_ABI sceHttpSetRequestContentLength(int32_t request, uint64_t content_length) {
    return ps4::guest_call<&http::sceHttpSetRequestContentLength>("sceHttpSetRequestContentLength", request, content_length);
}
PS4_REGISTER_NID("PTiFIUxCpJc", "sceHttpSetRequestContentLength", sceHttpSetRequestContentLength);

PS4_API int32_t PS4_SYSV_ABI sceHttpSendRequest(int32_t request, const void* post_data, size_t size) {
    return ps4::guest_call<&http::sceHttpSendRequest>("sceHttpSendRequest", request, post_data, size);
}
PS4_REGISTER_NID("1e2BNwI-XzE", "sceHttpSendRequest", sceHttpSendRequest);

PS4_API int32_t PS4_SYSV_ABI sceHttpGetStatusCode(int32_t request, int32_t* status_code) {
    return ps4::guest_call<&http::sceHttpGetStatusCode>("sceHttpGetStatusCode", request, status_code);
}
PS4_REGISTER_NID("0a2TBNfE3BU", "sceHttpGetStatusCode", sceHttpGetStatusCode);

PS4_API int32_t PS4_SYSV_ABI sceHttpGetResponseContentLength(int32_t request, int32_t* result, size_t* content_length) {
    return ps4::guest_call<&http::sceHttpGetResponseContentLength>("sceHttpGetResponseContentLength", request, result, content_length);
}
PS4_REGISTER_NID("yuO2H2Uvnos", "sceHttpGetResponseContentLength", sceHttpGetResponseContentLength);

PS4_API int32_t PS4_SYSV_ABI sceHttpReadData(int32_t request, void* data, uint32_t size) {
    return ps4::guest_call<&http::sceHttpReadData>("sceHttpReadData", request, data, size);
}
PS4_REGISTER_NID("P5pdoykPYTk", "sceHttpReadData", sceHttpReadData);

PS4_API int32_t PS4_SYSV_ABI sceHttpsEnableOption(int32_t id, uint32_t flags) {
    return ps4::guest_call<&http::sceHttpsEnableOption>("sceHttpsEnableOption", id, flags);
}
PS4_REGISTER_NID("f42K37mm5RM", "sceHttpsEnableOption", sceHttpsEnableOption);

PS4_API int32_t PS4_SYSV_ABI sceHttpsDisableOption(int32_t id, uint32_t flags) {
    return ps4::guest_call<&http::sceHttpsDisableOption>("sceHttpsDisableOption", id, flags);
}
PS4_REGISTER_NID("mSQCxzWTwVI", "sceHttpsDisableOption", sceHttpsDisableOption);

PS4_API int32_t PS4_SYSV_ABI sceHttpSetEpoll(int32_t request, http::EpollHandle handle, void* user_arg) {
    return ps4::guest_call<&http::sceHttpSetEpoll>("sceHttpSetEpoll", request, handle, user_arg);
}
PS4_REGISTER_NID("-xm7kZQNpHI", "sceHttpSetEpoll", sceHttpSetEpoll);

PS4_API int32_t PS4_SYSV_ABI sceHttpUnsetEpoll(int32_t request) {
    return ps4::guest_call<&http::sceHttpUnsetEpoll>("sceHttpUnsetEpoll", request);
}
PS4_REGISTER_NID("59tL1AQBb8U", "sceHttpUnsetEpoll", sceHttpUnsetEpoll);

PS4_API int32_t PS4_SYSV_ABI sceHttpWaitRequest(http::EpollHandle handle, http::NbEvent* events, int32_t max_events, int32_t timeout_us) {
    return ps4::guest_call<&http::sceHttpWaitRequest>("sceHttpWaitRequest", handle, events, max_events, timeout_us);
}
PS4_REGISTER_NID("qISjDHrxONc", "sceHttpWaitRequest", sceHttpWaitRequest);

PS4_API int32_t PS4_SYSV_ABI sceHttpAbortWaitRequest(http::EpollHandle handle) {
    return ps4::guest_call<&http::sceHttpAbortWaitRequest>("sceHttpAbortWaitRequest", handle);
}
PS4_REGISTER_NID("sWQiqKvYTVA", "sceHttpAbortWaitRequest", sceHttpAbortWaitRequest);

PS4_API int32_t PS4_SYSV_ABI sceHttpUriEscape(char* out, size_t* require, size_t prepare, const char* in) {
    return ps4::guest_call<&http::sceHttpUriEscape>("sceHttpUriEscape", out, require, prepare, in);
}
PS4_REGISTER_NID("YuOW3dDAKYc", "sceHttpUriEscape", sceHttpUriEscape);

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceHttp)
