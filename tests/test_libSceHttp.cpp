// Tests for libSceHttp (AGENTS.md §4): native API ps4::libSceHttp::*.

#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include "ps4/libSceHttp.h"
#include "ps4/libSceNet.h"
#include "ps4/libSceSsl.h"
#include "test_framework.hpp"

namespace http = ps4::libSceHttp;

TEST_CASE(sceHttpInit_and_sceHttpTerm) {
    // The test title's start-up: a 16 KiB net pool, a 256 KiB SSL pool, a 256 KiB HTTP pool.
    const int32_t pool = ps4::libSceNet::sceNetPoolCreate("net", 0x4000, 0);
    const int32_t ssl = ps4::libSceSsl::sceSslInit(0x40000);
    const int32_t h = http::sceHttpInit(pool, ssl, 0x40000);  // sceHttpInit
    CHECK(h > 0);
    CHECK_THROWS_WITH(http::sceHttpInit(pool + 100, ssl, 0x40000), "network pool");
    CHECK_THROWS_WITH(http::sceHttpInit(pool, ssl + 100, 0x40000), "SSL context");
    // Epoll handles (Bloodborne creates one per context and destroys it at shutdown).
    http::EpollHandle e1 = nullptr, e2 = nullptr;
    CHECK_EQ(http::sceHttpCreateEpoll(h, &e1), PS4_OK);  // sceHttpCreateEpoll
    CHECK_EQ(http::sceHttpCreateEpoll(h, &e2), PS4_OK);
    CHECK(e1 != nullptr && e2 != nullptr && e1 != e2);
    CHECK_EQ(http::epoll_handles(h), std::size_t{2});
    CHECK_EQ(http::sceHttpDestroyEpoll(h, e1), PS4_OK);  // sceHttpDestroyEpoll
    CHECK_THROWS_WITH(http::sceHttpDestroyEpoll(h, e1), "not an epoll handle");
    CHECK_THROWS_WITH(http::sceHttpDestroyEpoll(h + 99, e2), "not an epoll handle");
    CHECK_THROWS_WITH(http::sceHttpCreateEpoll(h + 99, &e1), "does not exist");
    CHECK_THROWS_WITH(http::sceHttpCreateEpoll(h, nullptr), "null handle output");
    CHECK_EQ(http::epoll_handles(h), std::size_t{1});

    CHECK_EQ(http::sceHttpTerm(h), PS4_OK);  // sceHttpTerm
    CHECK_EQ(http::epoll_handles(h), std::size_t{0});  // the context's handles went with it
    CHECK_THROWS_WITH(http::sceHttpTerm(h), "does not exist");
    CHECK_EQ(ps4::libSceSsl::sceSslTerm(ssl), PS4_OK);
    CHECK_EQ(ps4::libSceNet::sceNetPoolDestroy(pool), PS4_OK);
}

TEST_CASE(templates_timeouts_and_certificates) {
    const int32_t pool = ps4::libSceNet::sceNetPoolCreate("net", 0x4000, 0);
    const int32_t ssl = ps4::libSceSsl::sceSslInit(0x40000);
    const int32_t ctx = http::sceHttpInit(pool, ssl, 0x40000);
    // The test title's set-up: a template with its user agent, HTTP/1.1, auto proxy, 30 s timeouts.
    const int32_t t = http::sceHttpCreateTemplate(ctx, "agent/1.0", http::kVersion1_1, 1);  // sceHttpCreateTemplate
    CHECK(t > 0);
    CHECK_EQ(http::sceHttpSetConnectTimeOut(t, 30000000), PS4_OK);  // sceHttpSetConnectTimeOut
    CHECK_EQ(http::sceHttpSetRecvTimeOut(t, 30000000), PS4_OK);     // sceHttpSetRecvTimeOut
    CHECK_EQ(http::sceHttpSetSendTimeOut(t, 20000000), PS4_OK);     // sceHttpSetSendTimeOut
    CHECK_EQ(http::sceHttpSetResolveTimeOut(t, 5000000), PS4_OK);   // sceHttpSetResolveTimeOut
    CHECK_EQ(http::sceHttpSetResolveRetry(t, 2), PS4_OK);           // sceHttpSetResolveRetry
    const http::TemplateInfo info = http::template_info(t);
    CHECK_EQ(info.user_agent, std::string("agent/1.0"));
    CHECK_EQ(info.version, 2);
    CHECK(info.auto_proxy);
    CHECK_EQ(info.connect_timeout_us, 30000000u);
    CHECK_EQ(info.send_timeout_us, 20000000u);
    CHECK_EQ(info.resolve_timeout_us, 5000000u);
    CHECK_EQ(info.resolve_retry, 2);
    CHECK(!info.nonblocking);
    CHECK_EQ(http::sceHttpSetNonblock(t, 1), PS4_OK);  // sceHttpSetNonblock, as Bloodborne does
    CHECK(http::template_info(t).nonblocking);
    CHECK_EQ(http::sceHttpSetNonblock(t, 0), PS4_OK);
    CHECK(!http::template_info(t).nonblocking);
    CHECK_THROWS_WITH(http::sceHttpSetNonblock(ctx, 1), "not a template");
    // sceHttpAddRequestHeader: recorded as given (Bloodborne passes mode 0).
    CHECK_EQ(http::sceHttpAddRequestHeader(t, "Content-Type", "application/json", 0), PS4_OK);
    CHECK_EQ(http::sceHttpAddRequestHeader(t, "X-Id", "7", 1), PS4_OK);
    const auto headers = http::request_headers(t);
    CHECK_EQ(headers.size(), std::size_t{2});
    CHECK(headers[0].name == "Content-Type" && headers[0].value == "application/json" && headers[0].mode == 0);
    CHECK(headers[1].name == "X-Id" && headers[1].mode == 1u);
    CHECK_THROWS_WITH(http::sceHttpAddRequestHeader(t, nullptr, "v", 0), "null name or value");
    CHECK_THROWS_WITH(http::sceHttpAddRequestHeader(ctx, "a", "b", 0), "not a template");
    CHECK_THROWS_WITH(http::sceHttpSetResolveTimeOut(ctx, 1), "not a template");
    CHECK_THROWS_WITH(http::sceHttpSetResolveRetry(t, -1), "negative retry");
    CHECK_THROWS_WITH(http::sceHttpSetConnectTimeOut(ctx, 1), "not a template");
    CHECK_THROWS_WITH(http::sceHttpCreateTemplate(ctx, "a", 3, 0), "HTTP version 3");

    const unsigned char der[4] = {0x30, 0x82, 0x01, 0x00};
    const http::SslData a{der, sizeof der}, b{der, 2};
    const http::SslData* list[2] = {&a, &b};
    CHECK_EQ(http::sceHttpsLoadCert(ctx, 2, list, nullptr, nullptr), PS4_OK);  // sceHttpsLoadCert
    CHECK_EQ(http::ca_certificates(ctx), 2);
    CHECK_THROWS_WITH(http::sceHttpsLoadCert(ctx, 1, list, &a, nullptr), "client certificates");
    const http::SslData empty{nullptr, 0};
    const http::SslData* bad[1] = {&empty};
    CHECK_THROWS_WITH(http::sceHttpsLoadCert(ctx, 1, bad, nullptr, nullptr), "is empty");

    CHECK_EQ(http::sceHttpDeleteTemplate(t), PS4_OK);  // sceHttpDeleteTemplate
    CHECK_THROWS_WITH(http::sceHttpDeleteTemplate(t), "not a template");
    CHECK_EQ(http::sceHttpTerm(ctx), PS4_OK);
    CHECK_EQ(ps4::libSceSsl::sceSslTerm(ssl), PS4_OK);
    CHECK_EQ(ps4::libSceNet::sceNetPoolDestroy(pool), PS4_OK);
}

namespace {

struct Stack {
    int32_t pool, ssl, ctx, tmpl;
    Stack() {
        pool = ps4::libSceNet::sceNetPoolCreate("net", 0x4000, 0);
        ssl = ps4::libSceSsl::sceSslInit(0x40000);
        ctx = http::sceHttpInit(pool, ssl, 0x40000);
        tmpl = http::sceHttpCreateTemplate(ctx, "agent/1.0", http::kVersion1_1, 1);
    }
    ~Stack() {
        http::sceHttpTerm(ctx);
        ps4::libSceSsl::sceSslTerm(ssl);
        ps4::libSceNet::sceNetPoolDestroy(pool);
    }
};

}  // namespace

TEST_CASE(connections_and_requests_inherit_settings) {
    Stack s;
    CHECK_EQ(http::sceHttpSetConnectTimeOut(s.tmpl, 30000000), PS4_OK);
    CHECK_EQ(http::sceHttpAddRequestHeader(s.tmpl, "Accept", "*/*", 0), PS4_OK);
    CHECK_EQ(http::sceHttpsEnableOption(s.tmpl, 0x5), PS4_OK);  // sceHttpsEnableOption
    CHECK_EQ(http::sceHttpsDisableOption(s.tmpl, 0x4), PS4_OK);  // sceHttpsDisableOption
    CHECK_EQ(http::https_flags(s.tmpl), 0x1u);

    // sceHttpCreateConnectionWithURL: host, port and path out of the URL; settings copied.
    const int32_t c = http::sceHttpCreateConnectionWithURL(s.tmpl, "https://user@Example.com:8443/a/b?q=1", true);
    CHECK(c > 0);
    http::ObjectInfo ci = http::connection_info(c);
    CHECK_EQ(ci.context, s.ctx);
    CHECK_EQ(ci.parent, s.tmpl);
    CHECK_EQ(ci.scheme, std::string("https"));
    CHECK_EQ(ci.host, std::string("Example.com"));
    CHECK_EQ(ci.port, uint16_t{8443});
    CHECK_EQ(ci.path, std::string("/a/b?q=1"));
    CHECK(ci.keep_alive);
    CHECK_EQ(ci.settings.connect_timeout_us, 30000000u);
    CHECK_EQ(ci.https_flags, 0x1u);
    CHECK_EQ(ci.headers.size(), std::size_t{1});
    // Default ports, a bracketed IPv6 host, a URL without path.
    const int32_t c80 = http::sceHttpCreateConnectionWithURL(s.tmpl, "HTTP://host", false);
    CHECK_EQ(http::connection_info(c80).port, uint16_t{80});
    CHECK_EQ(http::connection_info(c80).path, std::string("/"));
    const int32_t c6 = http::sceHttpCreateConnectionWithURL(s.tmpl, "https://[::1]/x", false);
    CHECK_EQ(http::connection_info(c6).host, std::string("[::1]"));
    CHECK_EQ(http::connection_info(c6).port, uint16_t{443});
    // Bad URLs fail with the documented codes.
    CHECK_EQ(http::sceHttpCreateConnectionWithURL(s.tmpl, "example.com/x", false), http::kErrorInvalidUrl);
    CHECK_EQ(http::sceHttpCreateConnectionWithURL(s.tmpl, "https:///x", false), http::kErrorInvalidUrl);
    CHECK_EQ(http::sceHttpCreateConnectionWithURL(s.tmpl, "http://h:0/", false), http::kErrorInvalidUrl);
    CHECK_EQ(http::sceHttpCreateConnectionWithURL(s.tmpl, "http://h:70000/", false), http::kErrorInvalidUrl);
    CHECK_EQ(http::sceHttpCreateConnectionWithURL(s.tmpl, "http://h:8a/", false), http::kErrorInvalidUrl);
    CHECK_EQ(http::sceHttpCreateConnectionWithURL(s.tmpl, "ftp://h/", false), http::kErrorUnknownScheme);
    CHECK_THROWS_WITH(http::sceHttpCreateConnectionWithURL(s.ctx, "http://h/", false), "not a template");
    CHECK_THROWS_WITH(http::sceHttpCreateConnectionWithURL(s.tmpl, nullptr, false), "null URL");

    // A connection keeps its own settings: changing it leaves the template alone.
    CHECK_EQ(http::sceHttpSetConnectTimeOut(c, 1000), PS4_OK);
    CHECK_EQ(http::sceHttpsEnableOption(c, 0x2), PS4_OK);
    CHECK_EQ(http::template_info(s.tmpl).connect_timeout_us, 30000000u);
    CHECK_EQ(http::https_flags(s.tmpl), 0x1u);

    // sceHttpCreateRequestWithURL: copies the connection's settings.
    const int32_t r = http::sceHttpCreateRequestWithURL(c, http::kMethodPost, "https://example.com/api", 12);
    CHECK(r > 0);
    http::ObjectInfo ri = http::request_info(r);
    CHECK_EQ(ri.parent, c);
    CHECK_EQ(ri.method, http::kMethodPost);
    CHECK_EQ(ri.path, std::string("/api"));
    CHECK_EQ(ri.content_length, uint64_t{12});
    CHECK_EQ(ri.settings.connect_timeout_us, 1000u);
    CHECK_EQ(ri.https_flags, 0x3u);
    CHECK_EQ(http::sceHttpAddRequestHeader(r, "X-Req", "1", 0), PS4_OK);
    CHECK_EQ(http::request_info(r).headers.size(), std::size_t{2});
    CHECK_EQ(http::connection_info(c).headers.size(), std::size_t{1});
    CHECK_EQ(http::sceHttpSetRequestContentLength(r, 64), PS4_OK);  // sceHttpSetRequestContentLength
    CHECK_EQ(http::request_info(r).content_length, uint64_t{64});
    CHECK_EQ(http::sceHttpCreateRequestWithURL(c, 8, "https://example.com/", 0), http::kErrorUnknownMethod);
    CHECK_EQ(http::sceHttpCreateRequestWithURL(c, -1, "https://example.com/", 0), http::kErrorUnknownMethod);
    CHECK_EQ(http::sceHttpCreateRequestWithURL(c, 0, "nope", 0), http::kErrorInvalidUrl);
    CHECK_THROWS_WITH(http::sceHttpCreateRequestWithURL(s.tmpl, 0, "http://h/", 0), "not a connection");
    CHECK_THROWS_WITH(http::sceHttpSetRequestContentLength(c, 1), "not a request");

    // sceHttpDeleteConnection: the request stays usable.
    CHECK_EQ(http::sceHttpDeleteConnection(c), PS4_OK);
    CHECK_THROWS_WITH(http::sceHttpDeleteConnection(c), "not a connection");
    CHECK_EQ(http::request_info(r).method, http::kMethodPost);
    CHECK_EQ(http::sceHttpDeleteRequest(r), PS4_OK);  // sceHttpDeleteRequest
    CHECK_THROWS_WITH(http::sceHttpDeleteRequest(r), "not a request");
    CHECK_THROWS_WITH(http::sceHttpsEnableOption(r, 1), "not a template, connection or request");

    // sceHttpTerm takes the context's connections and requests with it.
    const int32_t r2 = http::sceHttpCreateRequestWithURL(c80, http::kMethodGet, "http://host/", 0);
    CHECK(r2 > 0);
    http::sceHttpTerm(s.ctx);
    CHECK_THROWS_WITH(http::request_info(r2), "not a request");
    CHECK_THROWS_WITH(http::connection_info(c80), "not a connection");
    s.ctx = http::sceHttpInit(s.pool, s.ssl, 0x40000);  // for the destructor
}

TEST_CASE(sending_fails_offline) {
    Stack s;
    const int32_t c = http::sceHttpCreateConnectionWithURL(s.tmpl, "https://example.com/", true);
    // Blocking: name resolution fails at once, there is no DNS server offline.
    const int32_t r = http::sceHttpCreateRequestWithURL(c, http::kMethodGet, "https://example.com/x", 0);
    int32_t status = 0, result = 0;
    size_t length = 0;
    char buf[16] = {};
    CHECK_EQ(http::sceHttpGetStatusCode(r, &status), http::kErrorBeforeSend);  // sceHttpGetStatusCode
    CHECK_EQ(http::sceHttpSendRequest(r, nullptr, 0), http::kErrorResolverNoDns);  // sceHttpSendRequest
    CHECK_EQ(http::sceHttpSendRequest(r, nullptr, 0), http::kErrorAfterSend);
    CHECK_EQ(http::sceHttpSetRequestContentLength(r, 4), http::kErrorAfterSend);
    // No response arrived: the response queries still say "not sent".
    CHECK_EQ(http::sceHttpGetStatusCode(r, &status), http::kErrorBeforeSend);
    CHECK_EQ(http::sceHttpGetResponseContentLength(r, &result, &length),  // sceHttpGetResponseContentLength
             http::kErrorBeforeSend);
    CHECK_EQ(http::sceHttpReadData(r, buf, sizeof buf), http::kErrorBeforeSend);  // sceHttpReadData
    CHECK_THROWS_WITH(http::sceHttpGetStatusCode(r, nullptr), "null output");
    CHECK_THROWS_WITH(http::sceHttpGetResponseContentLength(r, &result, nullptr), "null output");
    CHECK_THROWS_WITH(http::sceHttpReadData(r, nullptr, 4), "null buffer");
    CHECK_THROWS_WITH(http::sceHttpReadData(c, buf, 4), "not a request");
    CHECK_THROWS_WITH(http::sceHttpSendRequest(c, nullptr, 0), "not a request");

    // POST data is accepted and dropped.
    const char body[] = "{}";
    const int32_t post = http::sceHttpCreateRequestWithURL(c, http::kMethodPost, "https://example.com/p", 2);
    CHECK_EQ(http::sceHttpSendRequest(post, body, 2), http::kErrorResolverNoDns);
    CHECK_THROWS_WITH(http::sceHttpSendRequest(post, nullptr, 2), "post data at NULL");

    // Non-blocking (as Bloodborne sets its template): the same failure, in the same call.
    CHECK_EQ(http::sceHttpSetNonblock(c, 1), PS4_OK);
    const int32_t nb = http::sceHttpCreateRequestWithURL(c, http::kMethodGet, "https://example.com/nb", 0);
    CHECK_EQ(http::sceHttpSendRequest(nb, nullptr, 0), http::kErrorResolverNoDns);
    CHECK_EQ(http::sceHttpSetRequestContentLength(nb, 1), http::kErrorAfterSend);
    CHECK_EQ(http::sceHttpSendRequest(nb, nullptr, 0), http::kErrorAfterSend);
    CHECK_EQ(http::sceHttpGetStatusCode(nb, &status), http::kErrorBeforeSend);
}

TEST_CASE(epoll_waits_offline) {
    Stack s;
    CHECK_EQ(http::sceHttpSetNonblock(s.tmpl, 1), PS4_OK);
    const int32_t c = http::sceHttpCreateConnectionWithURL(s.tmpl, "https://example.com/", true);
    const int32_t r = http::sceHttpCreateRequestWithURL(c, http::kMethodGet, "https://example.com/x", 0);
    http::EpollHandle eh = nullptr;
    CHECK_EQ(http::sceHttpCreateEpoll(s.ctx, &eh), PS4_OK);
    int tag = 0;
    // Bloodborne's order: set the epoll, send, then poll the handle with timeout 0.
    CHECK_EQ(http::sceHttpSetEpoll(r, eh, &tag), PS4_OK);  // sceHttpSetEpoll
    void* arg = nullptr;
    CHECK(http::request_epoll(r, &arg) == eh && arg == &tag);
    CHECK_EQ(http::sceHttpSendRequest(r, nullptr, 0), http::kErrorResolverNoDns);
    alignas(8) unsigned char events[128 * 24];
    auto* ev = reinterpret_cast<http::NbEvent*>(events);
    CHECK_EQ(http::sceHttpWaitRequest(eh, ev, 128, 0), 0);  // sceHttpWaitRequest: nothing to report

    // A timeout is honoured (microseconds).
    const auto t0 = std::chrono::steady_clock::now();
    CHECK_EQ(http::sceHttpWaitRequest(eh, ev, 128, 20000), 0);
    CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(19));

    // sceHttpAbortWaitRequest ends a wait in progress.
    int32_t waited = 1;
    std::thread waiter([&] { waited = http::sceHttpWaitRequest(eh, ev, 128, 10000000); });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto t1 = std::chrono::steady_clock::now();
    CHECK_EQ(http::sceHttpAbortWaitRequest(eh), PS4_OK);  // sceHttpAbortWaitRequest
    waiter.join();
    CHECK_EQ(waited, http::kErrorAborted);
    CHECK(std::chrono::steady_clock::now() - t1 < std::chrono::seconds(5));
    // An abort with nobody waiting does not end a later wait.
    CHECK_EQ(http::sceHttpWaitRequest(eh, ev, 128, 0), 0);

    CHECK_THROWS_WITH(http::sceHttpWaitRequest(eh, nullptr, 1, 0), "events at NULL");
    CHECK_THROWS_WITH(http::sceHttpWaitRequest(eh, ev, 0, 0), "0 events");
    CHECK_THROWS_WITH(http::sceHttpWaitRequest(eh, ev, 1, -1), "negative timeout");
    int bogus = 0;
    CHECK_THROWS_WITH(http::sceHttpWaitRequest(&bogus, ev, 1, 0), "not an epoll handle");
    CHECK_THROWS_WITH(http::sceHttpAbortWaitRequest(&bogus), "not an epoll handle");
    CHECK_THROWS_WITH(http::sceHttpSetEpoll(r, &bogus, nullptr), "not an epoll handle");
    CHECK_THROWS_WITH(http::sceHttpSetEpoll(c, eh, nullptr), "not a request");

    // An epoll handle of another context is refused.
    const int32_t ctx2 = http::sceHttpInit(s.pool, s.ssl, 0x40000);
    http::EpollHandle other = nullptr;
    CHECK_EQ(http::sceHttpCreateEpoll(ctx2, &other), PS4_OK);
    CHECK_THROWS_WITH(http::sceHttpSetEpoll(r, other, nullptr), "not an epoll handle");
    CHECK_EQ(http::sceHttpTerm(ctx2), PS4_OK);

    CHECK_EQ(http::sceHttpUnsetEpoll(r), PS4_OK);  // sceHttpUnsetEpoll
    CHECK(http::request_epoll(r, &arg) == nullptr && arg == nullptr);
    CHECK_EQ(http::sceHttpUnsetEpoll(r), PS4_OK);
    CHECK_THROWS_WITH(http::sceHttpUnsetEpoll(c), "not a request");
    // Destroying the handle detaches the requests still attached to it.
    CHECK_EQ(http::sceHttpSetEpoll(r, eh, nullptr), PS4_OK);
    CHECK_EQ(http::sceHttpDestroyEpoll(s.ctx, eh), PS4_OK);
    CHECK(http::request_epoll(r, nullptr) == nullptr);
}

TEST_CASE(sceHttpUriEscape_percent_encodes) {
    // Size query first, then the escape, as titles do.
    size_t need = 0;
    CHECK_EQ(http::sceHttpUriEscape(nullptr, &need, 0, "a b/c?d=e&f"), PS4_OK);
    CHECK_EQ(need, std::size_t{22});  // 11 chars, 5 escaped (+2 each), NUL
    char out[32];
    size_t got = 0;
    CHECK_EQ(http::sceHttpUriEscape(out, &got, sizeof out, "a b/c?d=e&f"), PS4_OK);
    CHECK_EQ(std::string(out), std::string("a%20b%2Fc%3Fd%3De%26f"));
    CHECK_EQ(got, std::size_t{22});
    CHECK_EQ(std::string(out).size() + 1, got);
    // Unreserved characters stay; UTF-8 and other bytes become upper-case %XX.
    CHECK_EQ(http::sceHttpUriEscape(out, nullptr, sizeof out, "AZaz09-._~"), PS4_OK);
    CHECK_EQ(std::string(out), std::string("AZaz09-._~"));
    CHECK_EQ(http::sceHttpUriEscape(out, nullptr, sizeof out, "\xC3\xA9+%"), PS4_OK);
    CHECK_EQ(std::string(out), std::string("%C3%A9%2B%25"));
    CHECK_EQ(http::sceHttpUriEscape(out, &got, sizeof out, ""), PS4_OK);
    CHECK_EQ(std::string(out), std::string(""));
    CHECK_EQ(got, std::size_t{1});
    // Too small a buffer: out of size, buffer untouched, the needed size still reported.
    char small[4] = {'x', 'x', 'x', '\0'};
    CHECK_EQ(http::sceHttpUriEscape(small, &got, sizeof small, "a b"), http::kErrorOutOfSize);
    CHECK_EQ(got, std::size_t{6});
    CHECK_EQ(std::string(small), std::string("xxx"));
    char exact[6];
    CHECK_EQ(http::sceHttpUriEscape(exact, nullptr, sizeof exact, "a b"), PS4_OK);
    CHECK_EQ(std::string(exact), std::string("a%20b"));
    CHECK_THROWS_WITH(http::sceHttpUriEscape(out, &got, sizeof out, nullptr), "null input");
    CHECK_THROWS_WITH(http::sceHttpUriEscape(nullptr, nullptr, 0, "a"), "no output");
}

int main() { return tf::run_all(); }
