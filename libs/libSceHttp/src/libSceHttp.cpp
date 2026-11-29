// libSceHttp: hand-written functions. Generated stubs live in libSceHttp_stubs.gen.cpp.
//
// Relinked titles are offline (the user's choice; libSceNetCtl reports "disconnected"):
// contexts, templates and their settings are kept, but nothing is ever sent to a host.

#include "ps4/libSceHttp.h"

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
    std::vector<ps4::libSceHttp::RequestHeader> headers;
};

struct Epoll {
    int32_t context = 0;
};

std::mutex g_lock;
std::map<int32_t, Context> g_contexts;
std::map<Epoll*, std::unique_ptr<Epoll>> g_epolls;
std::map<int32_t, Template> g_templates;
int32_t g_next_id = 1;  // one id space for contexts and templates, as titles store them alike

Template& template_of(const char* fn, int32_t id) {
    const auto it = g_templates.find(id);
    if (it == g_templates.end()) {
        throw std::invalid_argument(std::string(fn) + ": " + std::to_string(id) + " is not a template");
    }
    return it->second;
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
    for (auto it = g_epolls.begin(); it != g_epolls.end();) {
        it = it->second->context == context ? g_epolls.erase(it) : std::next(it);
    }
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
    g_epolls.erase(it);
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
    template_of("sceHttpSetConnectTimeOut", id).connect_timeout_us = usec;
    return PS4_OK;
}

int32_t sceHttpSetSendTimeOut(int32_t id, uint32_t usec) {
    const std::lock_guard<std::mutex> guard(g_lock);
    template_of("sceHttpSetSendTimeOut", id).send_timeout_us = usec;
    return PS4_OK;
}

int32_t sceHttpSetRecvTimeOut(int32_t id, uint32_t usec) {
    const std::lock_guard<std::mutex> guard(g_lock);
    template_of("sceHttpSetRecvTimeOut", id).recv_timeout_us = usec;
    return PS4_OK;
}

int32_t sceHttpSetResolveTimeOut(int32_t id, uint32_t usec) {
    const std::lock_guard<std::mutex> guard(g_lock);
    template_of("sceHttpSetResolveTimeOut", id).resolve_timeout_us = usec;
    return PS4_OK;
}

int32_t sceHttpSetResolveRetry(int32_t id, int32_t retry) {
    if (retry < 0) throw std::invalid_argument("sceHttpSetResolveRetry: negative retry count");
    const std::lock_guard<std::mutex> guard(g_lock);
    template_of("sceHttpSetResolveRetry", id).resolve_retry = retry;
    return PS4_OK;
}

int32_t sceHttpAddRequestHeader(int32_t id, const char* name, const char* value, uint32_t mode) {
    if (name == nullptr || value == nullptr) throw std::invalid_argument("sceHttpAddRequestHeader: null name or value");
    const std::lock_guard<std::mutex> guard(g_lock);
    template_of("sceHttpAddRequestHeader", id).headers.push_back({name, value, mode});
    return PS4_OK;
}

std::vector<RequestHeader> request_headers(int32_t id) {
    const std::lock_guard<std::mutex> guard(g_lock);
    return template_of("request_headers", id).headers;
}

int32_t sceHttpSetNonblock(int32_t id, int32_t enable) {
    const std::lock_guard<std::mutex> guard(g_lock);
    template_of("sceHttpSetNonblock", id).nonblocking = enable != 0;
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
    const Template& t = template_of("template_info", id);
    return TemplateInfo{t.context, t.user_agent, t.version, t.auto_proxy, t.connect_timeout_us, t.send_timeout_us,
                        t.recv_timeout_us, t.resolve_timeout_us, t.resolve_retry, t.nonblocking};
}

int32_t ca_certificates(int32_t context) {
    const std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_contexts.find(context);
    return it == g_contexts.end() ? -1 : it->second.ca_certificates;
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

}  // extern "C"

PS4_DEFINE_NID_TABLE(libSceHttp)
